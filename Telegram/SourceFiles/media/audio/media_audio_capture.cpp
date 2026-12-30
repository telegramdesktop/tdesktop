/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "media/audio/media_audio_capture.h"

#include "base/timer.h"
#include "ffmpeg/ffmpeg_utility.h"
#include "media/audio/media_audio_capture_common.h"
#include "media/audio/media_audio_ffmpeg_loader.h"
#include "media/audio/media_audio_track.h"
#include "webrtc/webrtc_environment.h"

#include <al.h>
#include <alc.h>

#include <future>
#include <numbers>
#include <numeric>

namespace Media {
namespace Capture {
namespace {

constexpr auto kCaptureFrequency = Player::kDefaultFrequency;
constexpr auto kCaptureBufferSlice = 256 * 1024;
constexpr auto kCaptureUpdateDelta = crl::time(100);
constexpr auto kStartHighPassFrequency = 60.;
constexpr auto kStartHighPassQ = 1. / std::numbers::sqrt2;
constexpr auto kStartRampSamples = kCaptureFrequency * 20 / 1000;
constexpr auto kStartFilterSamples = kCaptureFrequency * 250 / 1000;
constexpr auto kStartBlendSamples = kCaptureFrequency * 20 / 1000;

struct StartCorrection {
	bool primed = false;
	float64 input1 = 0.;
	float64 input2 = 0.;
	float64 output1 = 0.;
	float64 output2 = 0.;
};

auto CaptureInstance = (Instance*)nullptr;

bool ErrorHappened(ALCdevice *device) {
	ALenum errCode;
	if ((errCode = alcGetError(device)) != ALC_NO_ERROR) {
		LOG(("Audio Capture Error: %1, %2").arg(errCode).arg((const char *)alcGetString(device, errCode)));
		return true;
	}
	return false;
}

[[nodiscard]] VoiceWaveform CollectWaveform(
		const QVector<uchar> &waveformVector) {
	if (waveformVector.isEmpty()) {
		return {};
	}
	auto waveform = VoiceWaveform();
	auto count = int64(waveformVector.size());
	auto sum = int64(0);
	if (count >= Player::kWaveformSamplesCount) {
		auto peaks = QVector<uint16>();
		peaks.reserve(Player::kWaveformSamplesCount);

		auto peak = uint16(0);
		for (auto i = int32(0); i < count; ++i) {
			auto sample = uint16(waveformVector.at(i)) * 256;
			if (peak < sample) {
				peak = sample;
			}
			sum += Player::kWaveformSamplesCount;
			if (sum >= count) {
				sum -= count;
				peaks.push_back(peak);
				peak = 0;
			}
		}

		auto sum = std::accumulate(peaks.cbegin(), peaks.cend(), 0LL);
		peak = std::max(int32(sum * 1.8 / peaks.size()), 2500);

		waveform.resize(peaks.size());
		for (int32 i = 0, l = peaks.size(); i != l; ++i) {
			waveform[i] = char(std::min(
				31U,
				uint32(std::min(peaks.at(i), peak)) * 31 / peak));
		}
	}
	return waveform;
}

void CorrectStart(
		StartCorrection &state,
		int position,
		gsl::span<int16> samples) {
	const auto count = std::min(
		int(samples.size()),
		kStartFilterSamples + kStartBlendSamples - position);
	if (count <= 0) {
		return;
	}
	const auto w = 2. * std::numbers::pi * kStartHighPassFrequency
		/ kCaptureFrequency;
	const auto cosine = std::cos(w);
	const auto alpha = std::sin(w) / (2. * kStartHighPassQ);
	const auto a0 = 1. + alpha;
	const auto b0 = (1. + cosine) / (2. * a0);
	const auto a1 = -2. * cosine / a0;
	const auto a2 = (1. - alpha) / a0;
	for (auto i = 0; i != count; ++i) {
		auto &sample = samples[i];
		const auto index = position + i;
		const auto input = float64(sample);
		if (!state.primed) {
			if (!sample) {
				continue;
			}
			state.primed = true;
			state.input1 = state.input2 = input;
		}
		const auto output = b0 * (input - 2. * state.input1 + state.input2)
			- a1 * state.output1
			- a2 * state.output2;
		state.input2 = std::exchange(state.input1, input);
		state.output2 = std::exchange(state.output1, output);
		const auto gain = std::min(index, kStartRampSamples)
			/ float64(kStartRampSamples);
		const auto blend = std::max(index - kStartFilterSamples, 0)
			/ float64(kStartBlendSamples);
		sample = int16(std::clamp(
			base::SafeRound(gain * (output + blend * (input - output))),
			float64(std::numeric_limits<int16>::min()),
			float64(std::numeric_limits<int16>::max())));
	}
}

} // namespace

class Instance::Inner final : public QObject {
public:
	Inner(QThread *thread);
	~Inner();

	void start(
		Webrtc::DeviceResolvedId id,
		Fn<void(Update)> updated,
		Fn<void()> error,
		Fn<void(Chunk)> externalProcessing,
		Fn<void(gsl::span<const int16>)> tap);
	void stop(Fn<void(Result&&)> callback = nullptr);
	void pause(bool value, Fn<void(Result&&)> callback);

private:
	void process();

	bool initializeFFmpeg();
	void freeFFmpeg();
	[[nodiscard]] bool processFrame(int32 offset, int32 framesize);
	void fail();

	[[nodiscard]] bool writeFrame(AVFrame *frame);

	// Writes the packets till EAGAIN is got from av_receive_packet()
	// Returns number of packets written or -1 on error
	[[nodiscard]] int writePackets();

	Fn<void(Chunk)> _externalProcessing;
	Fn<void(gsl::span<const int16>)> _tap;
	Fn<void(Update)> _updated;
	Fn<void()> _error;

	struct Private;
	const std::unique_ptr<Private> d;
	base::Timer _timer;
	QByteArray _captured;

	bool _paused = false;

};

void Start() {
	Assert(CaptureInstance == nullptr);
	CaptureInstance = new Instance();
	instance()->check();
}

void Finish() {
	delete base::take(CaptureInstance);
}

Instance::Instance() : _inner(std::make_unique<Inner>(&_thread)) {
	CaptureInstance = this;
	_thread.start();
}

void Instance::start(
		Fn<void(Chunk)> externalProcessing,
		Fn<void(gsl::span<const int16>)> tap) {
	_updates.fire_done();
	const auto id = Audio::Current().captureDeviceId();
	InvokeQueued(_inner.get(), [=] {
		_inner->start(id, [=](Update update) {
			crl::on_main(this, [=] {
				_updates.fire_copy(update);
			});
		}, [=] {
			crl::on_main(this, [=] {
				_updates.fire_error(Error::Other);
			});
		}, externalProcessing, tap);
		crl::on_main(this, [=] {
			_started = true;
		});
	});
}

void Instance::stop(Fn<void(Result&&)> callback) {
	const auto inner = _inner.get();
	InvokeQueued(inner, [=] {
		if (!callback) {
			inner->stop();
			crl::on_main(this, [=] { _started = false; });
			return;
		}
		inner->stop([=](Result &&result) {
			crl::on_main(this, [=, result = std::move(result)]() mutable {
				callback(std::move(result));
				_started = false;
			});
		});
	});
}

Fn<Result()> Instance::takeForDraft() {
	const auto promise = std::make_shared<std::promise<Result>>();
	const auto future = promise->get_future().share();
	const auto inner = _inner.get();
	InvokeQueued(inner, [=] {
		auto result = Result();
		inner->pause(true, [&](Result &&data) { result = std::move(data); });
		inner->stop();
		promise->set_value(std::move(result));
		crl::on_main(this, [=] { _started = false; });
	});
	return [=] { return future.get(); };
}

void Instance::pause(bool value, Fn<void(Result&&)> callback) {
	InvokeQueued(_inner.get(), [=] {
		auto done = callback
			? [=](Result &&result) {
				crl::on_main([=, result = std::move(result)]() mutable {
					callback(std::move(result));
				});
			}
			: std::move(callback);
		_inner->pause(value, std::move(done));
	});
}

void Instance::check() {
	_available = false;
	auto lock = QMutexLocker(Webrtc::OpenALDeviceListMutex());
	if (auto device = alcGetString(0, ALC_CAPTURE_DEFAULT_DEVICE_SPECIFIER)) {
		if (!QString::fromUtf8(device).isEmpty()) {
			_available = true;
			return;
		}
	}
	LOG(("Audio Error: No capture device found!"));
}

Instance::~Instance() {
	// Send _inner to it's thread for destruction.
	if (const auto context = _inner.get()) {
		InvokeQueued(context, [copy = base::take(_inner)]{});
	}

	// And wait for it to finish.
	_thread.quit();
	_thread.wait();
}

Instance *instance() {
	return CaptureInstance;
}

struct Instance::Inner::Private {
	ALCdevice *device = nullptr;
	AVOutputFormat *fmt = nullptr;
	uchar *ioBuffer = nullptr;
	AVIOContext *ioContext = nullptr;
	AVFormatContext *fmtContext = nullptr;
	AVStream *stream = nullptr;
	const AVCodec *codec = nullptr;
	AVCodecContext *codecContext = nullptr;
	int channels = 0;
	bool opened = false;
	bool processing = false;

	int srcSamples = 0;
	int dstSamples = 0;
	int maxDstSamples = 0;
	int dstSamplesSize = 0;
	int fullSamples = 0;
	uint8_t **srcSamplesData = nullptr;
	uint8_t **dstSamplesData = nullptr;
	SwrContext *swrContext = nullptr;

	int32 lastUpdate = 0;
	uint16 levelMax = 0;
	StartCorrection startCorrection;

	QByteArray data;
	int32 dataPos = 0;

	int64 waveformMod = 0;
	int64 waveformEach = (kCaptureFrequency / 100);
	uint16 waveformPeak = 0;
	QVector<uchar> waveform;

	static int ReadData(void *opaque, uint8_t *buf, int buf_size) {
		auto l = reinterpret_cast<Private*>(opaque);

		int32 nbytes = std::min(
			static_cast<int32>(l->data.size()) - l->dataPos,
			buf_size);
		if (nbytes <= 0) {
			return AVERROR_EOF;
		}

		memcpy(buf, l->data.constData() + l->dataPos, nbytes);
		l->dataPos += nbytes;
		return nbytes;
	}

#if DA_FFMPEG_CONST_WRITE_CALLBACK
	static int WriteData(void *opaque, const uint8_t *buf, int buf_size) {
#else
	static int WriteData(void *opaque, uint8_t *buf, int buf_size) {
#endif
		auto l = reinterpret_cast<Private*>(opaque);

		if (buf_size <= 0) return 0;
		if (l->dataPos + buf_size > l->data.size()) l->data.resize(l->dataPos + buf_size);
		memcpy(l->data.data() + l->dataPos, buf, buf_size);
		l->dataPos += buf_size;
		return buf_size;
	}

	static int64_t SeekData(void *opaque, int64_t offset, int whence) {
		auto l = reinterpret_cast<Private*>(opaque);

		int32 newPos = -1;
		switch (whence) {
		case SEEK_SET: newPos = offset; break;
		case SEEK_CUR: newPos = l->dataPos + offset; break;
		case SEEK_END: newPos = l->data.size() + offset; break;
		case AVSEEK_SIZE: {
			// Special whence for determining filesize without any seek.
			return l->data.size();
		} break;
		}
		if (newPos < 0) {
			return -1;
		}
		l->dataPos = newPos;
		return l->dataPos;
	}
};

Instance::Inner::Inner(QThread *thread)
: d(std::make_unique<Private>())
, _timer(thread, [=] { process(); }) {
	moveToThread(thread);
}

Instance::Inner::~Inner() {
	stop();
}

void Instance::Inner::fail() {
	stop();
	if (const auto error = base::take(_error)) {
		InvokeQueued(this, error);
	}
}

void Instance::Inner::start(
		Webrtc::DeviceResolvedId id,
		Fn<void(Update)> updated,
		Fn<void()> error,
		Fn<void(Chunk)> externalProcessing,
		Fn<void(gsl::span<const int16>)> tap) {
	_externalProcessing = std::move(externalProcessing);
	_tap = std::move(tap);
	_updated = std::move(updated);
	_error = std::move(error);
	if (_paused) {
		_paused = false;
	}

	// Start OpenAL Capture
	const auto utf = id.isDefault() ? std::string() : id.value.toStdString();
	d->device = alcCaptureOpenDevice(
		utf.empty() ? nullptr : utf.c_str(),
		kCaptureFrequency,
		AL_FORMAT_MONO16,
		kCaptureFrequency / 5);
	if (!d->device) {
		LOG(("Audio Error: capture device not present!"));
		fail();
		return;
	}
	alcCaptureStart(d->device);
	if (ErrorHappened(d->device)
		|| (!_externalProcessing && !initializeFFmpeg())) {
		alcCaptureCloseDevice(d->device);
		d->device = nullptr;
		freeFFmpeg();
		fail();
		return;
	}
	_timer.callEach(50);
	_captured.clear();
	_captured.reserve(kCaptureBufferSlice);
	DEBUG_LOG(("Audio Capture: started!"));
}

bool Instance::Inner::initializeFFmpeg() {
	// Create encoding context

	d->ioBuffer = (uchar*)av_malloc(FFmpeg::kAVBlockSize);

	d->ioContext = avio_alloc_context(d->ioBuffer, FFmpeg::kAVBlockSize, 1, static_cast<void*>(d.get()), &Private::ReadData, &Private::WriteData, &Private::SeekData);
	int res = 0;
	char err[AV_ERROR_MAX_STRING_SIZE] = { 0 };
	auto fmt = (const AVOutputFormat*)nullptr;
	auto i = (void*)nullptr;
	while ((fmt = av_muxer_iterate(&i))) {
		if (fmt->name == u"opus"_q) {
			break;
		}
	}
	if (!fmt) {
		LOG(("Audio Error: Unable to find opus AVOutputFormat for capture"));
		return false;
	}

	if ((res = avformat_alloc_output_context2(&d->fmtContext, (AVOutputFormat*)fmt, 0, 0)) < 0) {
		LOG(("Audio Error: Unable to avformat_alloc_output_context2 for capture, error %1, %2").arg(res).arg(av_make_error_string(err, sizeof(err), res)));
		return false;
	}
	d->fmtContext->pb = d->ioContext;
	d->fmtContext->flags |= AVFMT_FLAG_CUSTOM_IO;
	d->opened = true;

	// Add audio stream
	d->codec = avcodec_find_encoder(fmt->audio_codec);
	if (!d->codec) {
		LOG(("Audio Error: Unable to avcodec_find_encoder for capture"));
		return false;
	}
	d->stream = avformat_new_stream(d->fmtContext, d->codec);
	if (!d->stream) {
		LOG(("Audio Error: Unable to avformat_new_stream for capture"));
		return false;
	}
	d->stream->id = d->fmtContext->nb_streams - 1;
	d->codecContext = avcodec_alloc_context3(d->codec);
	if (!d->codecContext) {
		LOG(("Audio Error: Unable to avcodec_alloc_context3 for capture"));
		return false;
	}

	av_opt_set_int(d->codecContext, "refcounted_frames", 1, 0);

	d->codecContext->sample_fmt = AV_SAMPLE_FMT_FLTP;
	d->codecContext->bit_rate = 32000;
	d->codecContext->ch_layout = AV_CHANNEL_LAYOUT_MONO;
	d->channels = d->codecContext->ch_layout.nb_channels;
	d->codecContext->sample_rate = kCaptureFrequency;

	if (d->fmtContext->oformat->flags & AVFMT_GLOBALHEADER) {
		d->codecContext->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
	}

	// Open audio stream
	if ((res = avcodec_open2(d->codecContext, d->codec, nullptr)) < 0) {
		LOG(("Audio Error: Unable to avcodec_open2 for capture, error %1, %2").arg(res).arg(av_make_error_string(err, sizeof(err), res)));
		return false;
	}

	// Alloc source samples

	d->srcSamples = (d->codecContext->codec->capabilities & AV_CODEC_CAP_VARIABLE_FRAME_SIZE) ? 10000 : d->codecContext->frame_size;
	//if ((res = av_samples_alloc_array_and_samples(&d->srcSamplesData, 0, d->codecContext->channels, d->srcSamples, d->codecContext->sample_fmt, 0)) < 0) {
	//	LOG(("Audio Error: Unable to av_samples_alloc_array_and_samples for capture, error %1, %2").arg(res).arg(av_make_error_string(err, sizeof(err), res)));
	//	onStop(false);
	//	emit error();
	//	return;
	//}
	// Using _captured directly

	// Prepare resampling
	res = swr_alloc_set_opts2(
		&d->swrContext,
		&d->codecContext->ch_layout,
		d->codecContext->sample_fmt,
		d->codecContext->sample_rate,
		&d->codecContext->ch_layout,
		AV_SAMPLE_FMT_S16,
		d->codecContext->sample_rate,
		0,
		nullptr);
	if (res < 0 || !d->swrContext) {
		LOG(("Audio Error: Unable to swr_alloc_set_opts2 for capture, error %1, %2").arg(res).arg(av_make_error_string(err, sizeof(err), res)));
		return false;
	} else if ((res = swr_init(d->swrContext)) < 0) {
		LOG(("Audio Error: Unable to swr_init for capture, error %1, %2").arg(res).arg(av_make_error_string(err, sizeof(err), res)));
		return false;
	}
	d->maxDstSamples = d->srcSamples;
	if ((res = av_samples_alloc_array_and_samples(&d->dstSamplesData, 0, d->channels, d->maxDstSamples, d->codecContext->sample_fmt, 0)) < 0) {
		LOG(("Audio Error: Unable to av_samples_alloc_array_and_samples for capture, error %1, %2").arg(res).arg(av_make_error_string(err, sizeof(err), res)));
		return false;
	}
	d->dstSamplesSize = av_samples_get_buffer_size(0, d->channels, d->maxDstSamples, d->codecContext->sample_fmt, 0);
	if ((res = avcodec_parameters_from_context(d->stream->codecpar, d->codecContext)) < 0) {
		LOG(("Audio Error: Unable to avcodec_parameters_from_context for capture, error %1, %2").arg(res).arg(av_make_error_string(err, sizeof(err), res)));
		return false;
	}
	// Write file header
	if ((res = avformat_write_header(d->fmtContext, 0)) < 0) {
		LOG(("Audio Error: Unable to avformat_write_header for capture, error %1, %2").arg(res).arg(av_make_error_string(err, sizeof(err), res)));
		return false;
	}
	return true;
}

void Instance::Inner::freeFFmpeg() {
	if (d->codecContext) {
		avcodec_free_context(&d->codecContext);
		d->codecContext = nullptr;
	}
	if (d->srcSamplesData) {
		if (d->srcSamplesData[0]) {
			av_freep(&d->srcSamplesData[0]);
		}
		av_freep(&d->srcSamplesData);
	}
	if (d->dstSamplesData) {
		if (d->dstSamplesData[0]) {
			av_freep(&d->dstSamplesData[0]);
		}
		av_freep(&d->dstSamplesData);
	}
	d->fullSamples = 0;
	if (d->swrContext) {
		swr_free(&d->swrContext);
		d->swrContext = nullptr;
	}
	if (d->opened) {
		avformat_close_input(&d->fmtContext);
		d->opened = false;
	}
	if (d->ioContext) {
		av_freep(&d->ioContext->buffer);
		av_freep(&d->ioContext);
		d->ioBuffer = nullptr;
	} else if (d->ioBuffer) {
		av_freep(&d->ioBuffer);
	}
	if (d->fmtContext) {
		avformat_free_context(d->fmtContext);
		d->fmtContext = nullptr;
	}
	d->fmt = nullptr;
	d->stream = nullptr;
	d->codec = nullptr;

	d->lastUpdate = 0;
	d->levelMax = 0;
	d->startCorrection = StartCorrection();

	d->dataPos = 0;
	d->data.clear();

	d->waveformMod = 0;
	d->waveformPeak = 0;
	d->waveform.clear();
}

void Instance::Inner::pause(bool value, Fn<void(Result&&)> callback) {
	if (_paused != value && _timer.isActive() && !_externalProcessing) {
		process();
		if (value) {
			if (!_timer.isActive() || writePackets() < 0) {
				return;
			}
			const auto flushed = av_write_frame(d->fmtContext, nullptr);
			if (flushed < 0) {
				LOG(("Audio Error: Unable to flush the muxer for capture, "
					"error %1").arg(flushed));
				fail();
				return;
			}
		}
	}
	_paused = value;
	if (!_paused) {
		return;
	}
	if (callback) {
		callback({
			.bytes = d->fullSamples ? d->data : QByteArray(),
			.waveform = (d->fullSamples
				? CollectWaveform(d->waveform)
				: VoiceWaveform()),
			.duration = ((d->fullSamples * crl::time(1000))
				/ int64(kCaptureFrequency)),
		});
	}
}

void Instance::Inner::stop(Fn<void(Result&&)> callback) {
	if (!_timer.isActive()) {
		if (callback) {
			callback({});
		}
		return;
	}
	const auto pausedVoice = base::take(_paused) && !_externalProcessing;
	_timer.cancel();

	const auto needResult = (callback != nullptr);
	const auto hadDevice = (d->device != nullptr);
	if (hadDevice) {
		alcCaptureStop(d->device);
		if (d->processing) {
			Assert(!needResult); // stop in the middle of processing - error.
		} else if (!pausedVoice) {
			process(); // get last data
		}
		alcCaptureCloseDevice(d->device);
		d->device = nullptr;
	}
	_tap = nullptr;

	// Write what is left
	if (needResult && !_externalProcessing) {
		auto capturedSamples = static_cast<int>(_captured.size() / sizeof(short));
		// fail() in the last process() took _error, _captured is unusable.
		if (!_error || (_captured.size() % sizeof(short)) || (d->fullSamples + capturedSamples < kCaptureFrequency)) {
			d->fullSamples = 0;
			d->dataPos = 0;
			d->data.clear();
			d->waveformMod = 0;
			d->waveformPeak = 0;
			d->waveform.clear();
		} else {
			if (capturedSamples % d->srcSamples) {
				int32 s = _captured.size();
				_captured.resize(s + (d->srcSamples - (capturedSamples % d->srcSamples)) * sizeof(short));
				memset(_captured.data() + s, 0, _captured.size() - s);
			}

			int32 framesize = d->srcSamples * d->channels * sizeof(short), encoded = 0;
			while (_captured.size() >= encoded + framesize) {
				if (!processFrame(encoded, framesize)) {
					break;
				}
				encoded += framesize;
			}
			// Drain the codec.
			if (!writeFrame(nullptr) || encoded != _captured.size()) {
				d->fullSamples = 0;
				d->dataPos = 0;
				d->data.clear();
				d->waveformMod = 0;
				d->waveformPeak = 0;
				d->waveform.clear();
			}
		}
	}
	DEBUG_LOG(("Audio Capture: "
		"stopping (need result: %1), size: %2, samples: %3"
		).arg(Logs::b(callback != nullptr)
		).arg(d->data.size()
		).arg(d->fullSamples));
	_captured = QByteArray();

	// Finish stream
	if (needResult && hadDevice && d->fmtContext) {
		av_write_trailer(d->fmtContext);
	}

	QByteArray result = d->fullSamples ? d->data : QByteArray();
	VoiceWaveform waveform;
	qint32 samples = d->fullSamples;
	if (needResult && samples && !d->waveform.isEmpty()) {
		waveform = CollectWaveform(d->waveform);
	}
	if (hadDevice) {
		freeFFmpeg();
	}

	if (needResult) {
		callback({
			.bytes = result,
			.waveform = waveform,
			.duration = (samples * crl::time(1000)) / kCaptureFrequency,
		});
	}
}

void Instance::Inner::process() {
	Expects(!d->processing);

	if (_paused && _externalProcessing) {
		return;
	}

	d->processing = true;
	const auto guard = gsl::finally([&] { d->processing = false; });

	if (!d->device) {
		_timer.cancel();
		return;
	}
	ALint samples;
	alcGetIntegerv(d->device, ALC_CAPTURE_SAMPLES, 1, &samples);
	if (ErrorHappened(d->device)) {
		fail();
		return;
	}
	if (samples > 0) {
		// Get samples from OpenAL
		auto s = _captured.size();
		auto news = s + static_cast<int>(samples * sizeof(short));
		if (news / kCaptureBufferSlice > s / kCaptureBufferSlice) {
			_captured.reserve(((news / kCaptureBufferSlice) + 1) * kCaptureBufferSlice);
		}
		_captured.resize(news);
		alcCaptureSamples(d->device, (ALCvoid *)(_captured.data() + s), samples);
		if (ErrorHappened(d->device)) {
			fail();
			return;
		} else if (_paused) {
			_captured.resize(s);
			return;
		} else if (_externalProcessing) {
			_externalProcessing({
				.finished = crl::now(),
				.samples = base::take(_captured),
				.frequency = kCaptureFrequency,
			});
			return;
		}
		if (_tap) {
			_tap(gsl::make_span(
				reinterpret_cast<const int16*>(_captured.constData() + s),
				samples));
		}
		qint32 samplesFull = d->fullSamples + _captured.size() / sizeof(short);
		const auto fresh = reinterpret_cast<int16*>(_captured.data() + s);
		CorrectStart(
			d->startCorrection,
			samplesFull - samples,
			gsl::make_span(fresh, samples));

		// Count new recording level and update view
		for (auto ptr = (const short*)(_captured.constData() + s), end = (const short*)(_captured.constData() + news); ptr < end; ++ptr) {
			const auto value = uint16(std::abs(int(*ptr)));
			if (d->levelMax < value) {
				d->levelMax = value;
			}
		}
		const auto samplesSinceUpdate = samplesFull - d->lastUpdate;
		if (samplesSinceUpdate > kCaptureUpdateDelta * kCaptureFrequency / 1000) {
			_updated(Update{ .samples = samplesFull, .level = d->levelMax });
			d->lastUpdate = samplesFull;
			d->levelMax = 0;
		}
		// Write frames
		int32 framesize = d->srcSamples * d->channels * sizeof(short), encoded = 0;
		while (_captured.size() >= encoded + framesize) {
			if (!processFrame(encoded, framesize)) {
				return;
			}
			encoded += framesize;
		}

		// Collapse the buffer
		if (encoded > 0) {
			int32 goodSize = _captured.size() - encoded;
			memmove(_captured.data(), _captured.constData() + encoded, goodSize);
			_captured.resize(goodSize);
		}
	} else {
		DEBUG_LOG(("Audio Capture: no samples to capture."));
	}
}

bool Instance::Inner::processFrame(int32 offset, int32 framesize) {
	// Prepare audio frame

	if (framesize % sizeof(short)) { // in the middle of a sample
		LOG(("Audio Error: Bad framesize in writeFrame() for capture, framesize %1, %2").arg(framesize));
		fail();
		return false;
	}
	auto samplesCnt = static_cast<int>(framesize / sizeof(short));

	int res = 0;
	char err[AV_ERROR_MAX_STRING_SIZE] = { 0 };

	auto srcSamplesDataChannel = (short*)(_captured.data() + offset);
	auto srcSamplesData = &srcSamplesDataChannel;

	//	memcpy(d->srcSamplesData[0], _captured.constData() + offset, framesize);

	d->waveform.reserve(d->waveform.size() + (samplesCnt / d->waveformEach) + 1);
	for (short *ptr = srcSamplesDataChannel, *end = ptr + samplesCnt; ptr != end; ++ptr) {
		uint16 value = std::abs(int(*ptr));
		if (d->waveformPeak < value) {
			d->waveformPeak = value;
		}
		if (++d->waveformMod == d->waveformEach) {
			d->waveformMod -= d->waveformEach;
			d->waveform.push_back(uchar(d->waveformPeak / 256));
			d->waveformPeak = 0;
		}
	}

	// Convert to final format

	d->dstSamples = av_rescale_rnd(swr_get_delay(d->swrContext, d->codecContext->sample_rate) + d->srcSamples, d->codecContext->sample_rate, d->codecContext->sample_rate, AV_ROUND_UP);
	if (d->dstSamples > d->maxDstSamples) {
		d->maxDstSamples = d->dstSamples;
		av_freep(&d->dstSamplesData[0]);
		if ((res = av_samples_alloc(d->dstSamplesData, 0, d->channels, d->dstSamples, d->codecContext->sample_fmt, 1)) < 0) {
			LOG(("Audio Error: Unable to av_samples_alloc for capture, error %1, %2").arg(res).arg(av_make_error_string(err, sizeof(err), res)));
			fail();
			return false;
		}
		d->dstSamplesSize = av_samples_get_buffer_size(0, d->channels, d->maxDstSamples, d->codecContext->sample_fmt, 0);
	}

	if ((res = swr_convert(d->swrContext, d->dstSamplesData, d->dstSamples, (const uint8_t **)srcSamplesData, d->srcSamples)) < 0) {
		LOG(("Audio Error: Unable to swr_convert for capture, error %1, %2").arg(res).arg(av_make_error_string(err, sizeof(err), res)));
		fail();
		return false;
	}

	// Write audio frame

	const auto frame = FFmpeg::MakeFramePointer();

	frame->format = d->codecContext->sample_fmt;
	av_channel_layout_copy(&frame->ch_layout, &d->codecContext->ch_layout);
	frame->sample_rate = d->codecContext->sample_rate;
	frame->nb_samples = d->dstSamples;
	frame->pts = av_rescale_q(d->fullSamples, AVRational { 1, d->codecContext->sample_rate }, d->codecContext->time_base);

	avcodec_fill_audio_frame(frame.get(), d->channels, d->codecContext->sample_fmt, d->dstSamplesData[0], d->dstSamplesSize, 0);

	if (!writeFrame(frame.get())) {
		return false;
	}

	d->fullSamples += samplesCnt;

	return true;
}

bool Instance::Inner::writeFrame(AVFrame *frame) {
	int res = 0;
	char err[AV_ERROR_MAX_STRING_SIZE] = { 0 };

	res = avcodec_send_frame(d->codecContext, frame);
	if (res == AVERROR(EAGAIN)) {
		const auto packetsWritten = writePackets();
		if (packetsWritten < 0) {
			if (frame && packetsWritten == AVERROR_EOF) {
				LOG(("Audio Error: EOF in packets received when EAGAIN was got in avcodec_send_frame()"));
				fail();
				return false;
			}
			return (packetsWritten == AVERROR_EOF);
		} else if (!packetsWritten) {
			LOG(("Audio Error: No packets received when EAGAIN was got in avcodec_send_frame()"));
			fail();
			return false;
		}
		res = avcodec_send_frame(d->codecContext, frame);
	}
	if (res < 0) {
		LOG(("Audio Error: Unable to avcodec_send_frame for capture, error %1, %2").arg(res).arg(av_make_error_string(err, sizeof(err), res)));
		fail();
		return false;
	}

	if (!frame) { // drain
		if ((res = writePackets()) != AVERROR_EOF) {
			LOG(("Audio Error: not EOF in packets received when draining the codec, result %1").arg(res));
			fail();
			return false;
		}
	}
	return true;
}

int Instance::Inner::writePackets() {
	AVPacket *pkt = av_packet_alloc();
	const auto guard = gsl::finally([&] { av_packet_free(&pkt); });

	int res = 0;
	char err[AV_ERROR_MAX_STRING_SIZE] = { 0 };

	int written = 0;
	do {
		if ((res = avcodec_receive_packet(d->codecContext, pkt)) < 0) {
			if (res == AVERROR(EAGAIN)) {
				return written;
			} else if (res == AVERROR_EOF) {
				return res;
			}
			LOG(("Audio Error: Unable to avcodec_receive_packet for capture, error %1, %2").arg(res).arg(av_make_error_string(err, sizeof(err), res)));
			fail();
			return res;
		}

		av_packet_rescale_ts(pkt, d->codecContext->time_base, d->stream->time_base);
		pkt->stream_index = d->stream->index;
		if ((res = av_write_frame(d->fmtContext, pkt)) < 0) {
			LOG(("Audio Error: Unable to av_write_frame for capture, error %1, %2").arg(res).arg(av_make_error_string(err, sizeof(err), res)));
			fail();
			return -1;
		}

		++written;
		av_packet_unref(pkt);
	} while (true);
	return written;
}

} // namespace Capture
} // namespace Media
