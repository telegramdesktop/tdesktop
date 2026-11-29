/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "calls/broadcast/calls_broadcast_unified_player.h"

#include "base/concurrent_timer.h"
#include "calls/broadcast/calls_broadcast_unified_part.h"
#include "ffmpeg/ffmpeg_bytes_io_wrap.h"
#include "ffmpeg/ffmpeg_utility.h"
#include "media/streaming/media_streaming_utility.h"
#include "media/media_common.h"

namespace Calls::Broadcast {
namespace {

using Media::Streaming::Stream;
using Media::Streaming::kMaxFrameArea;

constexpr auto kChannels = 2;
constexpr auto kRate = int(kUnifiedSamplesPerMs * 1000);
constexpr auto kMaxPartFrames = 2 * kRate;
constexpr auto kMaxPartPackets = 1024;
constexpr auto kOpenAhead = 500 * kUnifiedSamplesPerMs;
constexpr auto kRealignDistance = 80 * kUnifiedSamplesPerMs;
constexpr auto kTick = crl::time(10);
constexpr auto kReportPeriod = crl::time(250);
constexpr auto kMaxGain = 2.;
constexpr auto kUnityGainDelta = 0.01;

struct Demuxed {
	Stream audio;
	Stream video;
};

[[nodiscard]] Stream SelectStream(
		not_null<AVFormatContext*> format,
		AVMediaType type) {
	auto result = Stream();
	const auto index = av_find_best_stream(
		format,
		type,
		-1,
		-1,
		nullptr,
		0);
	if (index < 0) {
		return result;
	}
	const auto info = format->streams[index];
	result.parameters = FFmpeg::CopyCodecParameters(info->codecpar);
	if (!result.parameters) {
		return result;
	}
	result.index = index;
	result.timeBase = info->time_base;
	result.duration = Media::kDurationUnavailable;
	result.aspect = FFmpeg::ValidateAspectRatio(
		info->sample_aspect_ratio);
	return result;
}

[[nodiscard]] std::optional<Demuxed> Demux(const QByteArray &bytes) {
	const auto header = ParseUnifiedHeader(bytes);
	if (!header) {
		return std::nullopt;
	}
	auto wrap = FFmpeg::ReadBytesWrap{
		.size = bytes.size() - header->sliceOffset,
		.data = reinterpret_cast<const uchar*>(bytes.constData())
			+ header->sliceOffset,
	};
	const auto format = FFmpeg::MakeFormatPointer(
		&wrap,
		&FFmpeg::ReadBytesWrap::Read,
		nullptr,
		&FFmpeg::ReadBytesWrap::Seek);
	if (!format) {
		return std::nullopt;
	}
	auto result = Demuxed{
		.audio = SelectStream(format.get(), AVMEDIA_TYPE_AUDIO),
		.video = SelectStream(format.get(), AVMEDIA_TYPE_VIDEO),
	};
	result.video.rotation = header->rotation;
	auto packet = FFmpeg::Packet();
	for (auto count = 0; count != kMaxPartPackets; ++count) {
		if (av_read_frame(format.get(), &packet.fields()) < 0) {
			break;
		}
		const auto index = packet.fields().stream_index;
		if (index == result.audio.index) {
			result.audio.queue.push_back(std::move(packet));
		} else if (index == result.video.index) {
			result.video.queue.push_back(std::move(packet));
		} else {
			av_packet_unref(&packet.fields());
		}
	}
	if (!result.video.queue.empty()) {
		result.video.queue.emplace_back();
	}
	return result;
}

[[nodiscard]] bool SameAudio(const Stream &was, const Stream &now) {
	const auto a = was.parameters.get();
	const auto b = now.parameters.get();
	return a
		&& b
		&& (a->codec_id == b->codec_id)
		&& (a->format == b->format)
		&& (a->sample_rate == b->sample_rate)
		&& (a->ch_layout.nb_channels == b->ch_layout.nb_channels)
		&& (av_cmp_q(was.timeBase, now.timeBase) == 0);
}

[[nodiscard]] bool KnownTime(crl::time position) {
	return (position >= -Media::kDurationMax)
		&& (position <= Media::kDurationMax);
}

[[nodiscard]] QSize DisplaySize(
		const Stream &video,
		not_null<const AVFrame*> frame) {
	const auto own = frame->sample_aspect_ratio;
	const auto aspect = (own.num > 0 && own.den > 0)
		? FFmpeg::ValidateAspectRatio(own)
		: video.aspect;
	return FFmpeg::CorrectByAspect(
		QSize(frame->width, frame->height),
		aspect);
}

[[nodiscard]] FFmpeg::FramePointer MakeI420Frame(QSize size) {
	auto result = FFmpeg::MakeFramePointer();
	if (!result) {
		return nullptr;
	}
	result->format = AV_PIX_FMT_YUV420P;
	result->width = size.width();
	result->height = size.height();
	const auto error = FFmpeg::AvErrorWrap(
		av_frame_get_buffer(result.get(), 0));
	if (error) {
		FFmpeg::LogError(u"av_frame_get_buffer"_q, error);
		return nullptr;
	}
	return result;
}

[[nodiscard]] int16 Scaled(int16 value, float64 gain) {
	constexpr auto kMin = int(std::numeric_limits<int16>::min());
	constexpr auto kMax = int(std::numeric_limits<int16>::max());
	return int16(std::clamp(int(value * gain), kMin, kMax));
}

void CopyFrame(
		const int16 *source,
		int16 *target,
		int channels,
		bool scale,
		float64 gain) {
	for (auto channel = 0; channel != channels; ++channel) {
		const auto value = source[std::min(channel, kChannels - 1)];
		target[channel] = scale ? Scaled(value, gain) : value;
	}
}

} // namespace

class UnifiedPlayer::Shared final {
public:
	void add(int64 start, std::vector<int16> &&pcm);
	void clear();
	void dropBefore(int64 position);
	void anchor(int64 position, bool playing);
	void setVolume(float64 volume);
	void pull(int16 *samples, int frames, int channels);
	[[nodiscard]] int64 clock() const;

private:
	struct Chunk {
		int64 start = 0;
		int64 end = 0;
		std::vector<int16> pcm;
	};

	[[nodiscard]] int64 clockLocked(crl::time now) const;
	void mixLocked(int16 *samples, int frames, int channels) const;

	mutable QMutex _mutex;
	std::deque<Chunk> _chunks;
	int64 _anchor = 0;
	int64 _cursor = 0;
	crl::time _anchorTime = 0;
	float64 _volume = 1.;
	bool _playing = false;
	bool _aligned = false;

};

class UnifiedPlayer::Playback final {
public:
	Playback(
		crl::weak_on_queue<Playback> weak,
		std::shared_ptr<Shared> shared,
		Fn<void(int64 position, bool playing)> report);

	void setPosition(int64 position);
	void deliver(Segment &&segment);
	void discard(std::vector<PartRequest> &&requests);
	void setSink(std::weak_ptr<Webrtc::SinkInterface> sink);
	void interrupt();

private:
	struct Opened {
		PlacedPart placed;
		Stream video;
		FFmpeg::FramePointer next;
		int64 nextAt = 0;
		crl::time origin = Media::kTimeUnknown;
	};

	void tick();

	void openAhead(int64 clock);
	void open(LoadedPart &&part);
	[[nodiscard]] std::vector<int16> decodeAudio(
		Stream &&audio,
		bool contiguous);
	[[nodiscard]] bool appendAudio(std::vector<int16> &pcm);
	void resetAudio();
	void presentAt(int64 clock);
	[[nodiscard]] bool readFrame(Opened &part);
	void finishVideo(Opened &part);
	void present(const Opened &part, not_null<AVFrame*> frame);
	void releasePlayed(int64 clock);
	void clearOpened();
	void report(int64 clock, bool playing);
	[[nodiscard]] int64 positionAt(int64 clock) const;

	const crl::weak_on_queue<Playback> _weak;
	const std::shared_ptr<Shared> _shared;
	const Fn<void(int64 position, bool playing)> _report;
	std::weak_ptr<Webrtc::SinkInterface> _sink;
	std::deque<LoadedPart> _delivered;
	std::deque<Opened> _opened;
	std::optional<PlacedPart> _last;
	Stream _audio;
	FFmpeg::SwresamplePointer _swr;
	FFmpeg::SwscalePointer _swscale;
	FFmpeg::FramePointer _converted;
	crl::time _reportedAt = 0;
	bool _playing = false;
	base::ConcurrentTimer _timer;

};

void UnifiedPlayer::Shared::add(int64 start, std::vector<int16> &&pcm) {
	const auto end = start + int64(pcm.size()) / kChannels;
	QMutexLocker lock(&_mutex);
	_chunks.push_back({
		.start = start,
		.end = end,
		.pcm = std::move(pcm),
	});
}

void UnifiedPlayer::Shared::clear() {
	auto released = std::deque<Chunk>();
	QMutexLocker lock(&_mutex);
	std::swap(released, _chunks);
}

void UnifiedPlayer::Shared::dropBefore(int64 position) {
	auto released = std::vector<Chunk>();
	QMutexLocker lock(&_mutex);
	const auto keep = position - kRealignDistance;
	while (!_chunks.empty() && _chunks.front().end <= keep) {
		released.push_back(std::move(_chunks.front()));
		_chunks.pop_front();
	}
}

void UnifiedPlayer::Shared::anchor(int64 position, bool playing) {
	const auto now = crl::now();
	QMutexLocker lock(&_mutex);
	_anchor = position;
	_anchorTime = now;
	_playing = playing;
	_aligned = false;
}

void UnifiedPlayer::Shared::setVolume(float64 volume) {
	QMutexLocker lock(&_mutex);
	_volume = std::clamp(volume, 0., kMaxGain);
}

void UnifiedPlayer::Shared::pull(int16 *samples, int frames, int channels) {
	std::fill_n(samples, frames * channels, int16(0));
	const auto now = crl::now();
	QMutexLocker lock(&_mutex);
	if (!_playing) {
		return;
	}
	const auto clock = clockLocked(now);
	if (!_aligned || _cursor < clock - kRealignDistance) {
		_cursor = clock;
		_aligned = true;
	} else if (_cursor > clock + kRealignDistance) {
		return;
	}
	mixLocked(samples, frames, channels);
	_cursor += frames;
}

int64 UnifiedPlayer::Shared::clock() const {
	const auto now = crl::now();
	QMutexLocker lock(&_mutex);
	return clockLocked(now);
}

int64 UnifiedPlayer::Shared::clockLocked(crl::time now) const {
	return _playing
		? (_anchor + (now - _anchorTime) * kUnifiedSamplesPerMs)
		: _anchor;
}

void UnifiedPlayer::Shared::mixLocked(
		int16 *samples,
		int frames,
		int channels) const {
	const auto till = _cursor + frames;
	const auto scale = (std::abs(_volume - 1.) > kUnityGainDelta);
	for (const auto &chunk : _chunks) {
		if (chunk.start >= till) {
			break;
		}
		const auto from = std::max(_cursor, chunk.start);
		const auto to = std::min(till, chunk.end);
		for (auto i = from; i < to; ++i) {
			const auto in = (i - chunk.start) * kChannels;
			const auto out = (i - _cursor) * channels;
			CopyFrame(
				chunk.pcm.data() + in,
				samples + out,
				channels,
				scale,
				_volume);
		}
	}
}

UnifiedPlayer::Playback::Playback(
	crl::weak_on_queue<Playback> weak,
	std::shared_ptr<Shared> shared,
	Fn<void(int64 position, bool playing)> report)
: _weak(std::move(weak))
, _shared(std::move(shared))
, _report(std::move(report))
, _timer(_weak, [=] { tick(); }) {
}

void UnifiedPlayer::Playback::setPosition(int64 position) {
	_delivered.clear();
	clearOpened();
	_playing = false;
	_shared->anchor(position * kUnifiedSamplesPerMs, false);
}

void UnifiedPlayer::Playback::deliver(Segment &&segment) {
	for (auto &part : segment.parts) {
		_delivered.push_back(std::move(part));
	}
	tick();
}

void UnifiedPlayer::Playback::discard(std::vector<PartRequest> &&requests) {
	std::erase_if(_delivered, [&](const LoadedPart &part) {
		return ranges::contains(requests, part.request);
	});
}

void UnifiedPlayer::Playback::setSink(
		std::weak_ptr<Webrtc::SinkInterface> sink) {
	_sink = std::move(sink);
}

void UnifiedPlayer::Playback::interrupt() {
	_timer.cancel();
	_sink.reset();
}

void UnifiedPlayer::Playback::tick() {
	auto clock = _shared->clock();
	openAhead(clock);
	const auto end = _last ? PlacedEnd(*_last) : clock;
	if (!_playing && end > clock) {
		_playing = true;
		_shared->anchor(clock, true);
		report(clock, true);
	} else if (_playing && end <= clock) {
		clock = end;
		_playing = false;
		_shared->anchor(clock, false);
		report(clock, false);
	} else if (_playing && crl::now() - _reportedAt >= kReportPeriod) {
		report(clock, true);
	}
	presentAt(clock);
	releasePlayed(clock);
	if (_playing) {
		_timer.callOnce(kTick);
	}
}

void UnifiedPlayer::Playback::openAhead(int64 clock) {
	while (!_delivered.empty()
		&& (!_last || PlacedEnd(*_last) - clock < kOpenAhead)) {
		auto part = std::move(_delivered.front());
		_delivered.pop_front();
		open(std::move(part));
	}
}

void UnifiedPlayer::Playback::open(LoadedPart &&part) {
	const auto timestamp = part.request.timestamp;
	const auto previous = _last ? &*_last : nullptr;
	const auto contiguous = ContinuesAudio(previous, timestamp);
	auto demuxed = Demux(part.bytes);
	if (!demuxed) {
		LOG(("Voice Chat Stream Error: Bad unified part %1."
			).arg(timestamp));
		demuxed.emplace();
	}
	auto pcm = decodeAudio(std::move(demuxed->audio), contiguous);
	const auto placed = PlacedPart{
		.timestamp = timestamp,
		.start = PlacedStart(previous, timestamp),
		.audio = int64(pcm.size() / kChannels),
	};
	if (!pcm.empty()) {
		_shared->add(placed.start, std::move(pcm));
	}
	_last = placed;
	_opened.push_back(Opened{
		.placed = placed,
		.video = std::move(demuxed->video),
		.nextAt = placed.start,
	});
}

std::vector<int16> UnifiedPlayer::Playback::decodeAudio(
		Stream &&audio,
		bool contiguous) {
	if (!audio.parameters || audio.queue.empty()) {
		resetAudio();
		return {};
	}
	if (!contiguous || !SameAudio(_audio, audio)) {
		resetAudio();
		_audio.codec = FFmpeg::MakeCodecPointer({
			.parameters = audio.parameters.get(),
			.timeBase = audio.timeBase,
		});
		_audio.decodedFrame = FFmpeg::MakeFramePointer();
		if (!_audio.codec || !_audio.decodedFrame) {
			resetAudio();
			return {};
		}
		_audio.parameters = std::move(audio.parameters);
		_audio.timeBase = audio.timeBase;
	}
	_audio.queue = std::move(audio.queue);
	auto result = std::vector<int16>();
	while (true) {
		const auto error = Media::Streaming::ReadNextFrame(_audio);
		if (error.code() == AVERROR(EAGAIN)) {
			return result;
		} else if (error) {
			FFmpeg::LogError(u"avcodec_receive_frame"_q, error);
		} else if (appendAudio(result)) {
			continue;
		}
		resetAudio();
		return {};
	}
}

bool UnifiedPlayer::Playback::appendAudio(std::vector<int16> &pcm) {
	const auto frame = _audio.decodedFrame.get();
	if (frame->nb_samples <= 0) {
		return true;
	}
	auto stereo = AVChannelLayout AV_CHANNEL_LAYOUT_STEREO;
	_swr = FFmpeg::MakeSwresamplePointer(
		&frame->ch_layout,
		AVSampleFormat(frame->format),
		frame->sample_rate,
		&stereo,
		AV_SAMPLE_FMT_S16,
		kRate,
		&_swr);
	if (!_swr) {
		return false;
	}
	const auto written = int(pcm.size() / kChannels);
	const auto upper = swr_get_out_samples(_swr.get(), frame->nb_samples);
	if (upper < 0) {
		FFmpeg::LogError(
			u"swr_get_out_samples"_q,
			FFmpeg::AvErrorWrap(upper));
		return false;
	} else if (upper > kMaxPartFrames - written) {
		LOG(("Voice Chat Stream Error: Long unified part audio."));
		return false;
	} else if (!upper) {
		return true;
	}
	pcm.resize((written + upper) * kChannels);
	const auto start = pcm.data() + written * kChannels;
	auto out = reinterpret_cast<uint8_t*>(start);
	const auto converted = swr_convert(
		_swr.get(),
		&out,
		upper,
		const_cast<const uint8_t**>(frame->extended_data),
		frame->nb_samples);
	if (converted < 0) {
		FFmpeg::LogError(
			u"swr_convert"_q,
			FFmpeg::AvErrorWrap(converted));
		return false;
	}
	pcm.resize((written + converted) * kChannels);
	return true;
}

void UnifiedPlayer::Playback::resetAudio() {
	_audio = Stream();
	_swr = nullptr;
}

void UnifiedPlayer::Playback::presentAt(int64 clock) {
	auto current = (Opened*)nullptr;
	for (auto &part : _opened) {
		if (part.placed.start > clock) {
			break;
		}
		current = &part;
	}
	if (!current) {
		return;
	}
	auto due = FFmpeg::FramePointer();
	while (current->next || readFrame(*current)) {
		if (current->nextAt > clock) {
			break;
		}
		due = std::move(current->next);
	}
	if (due) {
		present(*current, due.get());
	}
}

bool UnifiedPlayer::Playback::readFrame(Opened &part) {
	auto &video = part.video;
	if (!video.codec) {
		if (!video.parameters) {
			return false;
		}
		video.codec = FFmpeg::MakeCodecPointer({
			.parameters = video.parameters.get(),
			.timeBase = video.timeBase,
			.videoMaxArea = kMaxFrameArea,
		});
	}
	if (!video.decodedFrame) {
		video.decodedFrame = FFmpeg::MakeFramePointer();
	}
	if (!video.codec || !video.decodedFrame) {
		finishVideo(part);
		return false;
	}
	const auto error = Media::Streaming::ReadNextFrame(video);
	if (error) {
		if (error.code() != AVERROR_EOF) {
			FFmpeg::LogError(u"avcodec_receive_frame"_q, error);
		}
		finishVideo(part);
		return false;
	}
	const auto frame = video.decodedFrame.get();
	const auto display = DisplaySize(video, frame);
	if (!Media::ValidFrameSize(frame->width, frame->height, kMaxFrameArea)
		|| !Media::ValidFrameSize(display, kMaxFrameArea)) {
		LOG(("Voice Chat Stream Error: Bad unified frame %1x%2."
			).arg(frame->width).arg(frame->height));
		finishVideo(part);
		return false;
	}
	const auto position = Media::Streaming::FramePosition(video);
	if (KnownTime(position)) {
		if (!KnownTime(part.origin)) {
			part.origin = position;
		}
		const auto offset = std::clamp(
			position - part.origin,
			crl::time(0),
			crl::time(kUnifiedPartMs));
		const auto shift = offset * kUnifiedSamplesPerMs;
		part.nextAt = part.placed.start + shift;
	}
	part.next = std::move(video.decodedFrame);
	return true;
}

void UnifiedPlayer::Playback::finishVideo(Opened &part) {
	part.video.codec = nullptr;
	part.video.parameters = nullptr;
	part.video.decodedFrame = nullptr;
	part.video.queue.clear();
}

void UnifiedPlayer::Playback::present(
		const Opened &part,
		not_null<AVFrame*> frame) {
	const auto sink = _sink.lock();
	if (!sink) {
		return;
	}
	const auto rotation = part.video.rotation;
	const auto size = QSize(frame->width, frame->height);
	const auto display = DisplaySize(part.video, frame);
	if (frame->format == AV_PIX_FMT_YUV420P && display == size) {
		Webrtc::PushFrame(sink, frame, rotation);
		return;
	}
	_swscale = FFmpeg::MakeSwscalePointer(
		size,
		frame->format,
		display,
		AV_PIX_FMT_YUV420P,
		&_swscale);
	if (!_swscale) {
		return;
	} else if (!_converted
		|| _converted->width != display.width()
		|| _converted->height != display.height()) {
		_converted = MakeI420Frame(display);
		if (!_converted) {
			return;
		}
	}
	const auto scaled = sws_scale(
		_swscale.get(),
		frame->data,
		frame->linesize,
		0,
		frame->height,
		_converted->data,
		_converted->linesize);
	if (scaled > 0) {
		Webrtc::PushFrame(sink, _converted.get(), rotation);
	}
}

void UnifiedPlayer::Playback::releasePlayed(int64 clock) {
	while (!_opened.empty()
		&& PlacedEnd(_opened.front().placed) <= clock) {
		_opened.pop_front();
	}
	_shared->dropBefore(clock);
}

void UnifiedPlayer::Playback::clearOpened() {
	_opened.clear();
	_last = std::nullopt;
	resetAudio();
	_shared->clear();
}

void UnifiedPlayer::Playback::report(int64 clock, bool playing) {
	_reportedAt = crl::now();
	_report(positionAt(clock), playing);
}

int64 UnifiedPlayer::Playback::positionAt(int64 clock) const {
	auto current = (_opened.empty() && _last) ? &*_last : nullptr;
	for (const auto &part : _opened) {
		if (part.placed.start > clock) {
			break;
		}
		current = &part.placed;
	}
	return current
		? PlacedPosition(*current, clock)
		: (clock / kUnifiedSamplesPerMs);
}

UnifiedPlayer::UnifiedPlayer(
	SessionDescriptor &&descriptor,
	rpl::producer<Webrtc::DeviceResolvedId> playbackDeviceId)
: Session(std::move(descriptor), Format::Unified)
, _shared(std::make_shared<Shared>())
, _playback(
	_shared,
	[=, weak = base::make_weak(this)](int64 position, bool playing) {
		crl::on_main(weak, [=] { reported(position, playing); });
	})
, _playbackDeviceId(std::move(playbackDeviceId)) {
}

UnifiedPlayer::~UnifiedPlayer() {
	stop();
	_playback.with([](Playback &playback) { playback.interrupt(); });
}

void UnifiedPlayer::setVolume(float64 volume) {
	_shared->setVolume(volume);
}

void UnifiedPlayer::setVideoSink(std::weak_ptr<Webrtc::SinkInterface> sink) {
	_playback.with([sink = std::move(sink)](Playback &playback) mutable {
		playback.setSink(std::move(sink));
	});
}

void UnifiedPlayer::broadcastDeliver(Segment &&segment) {
	_playback.with([
		segment = std::move(segment)
	](Playback &playback) mutable {
		playback.deliver(std::move(segment));
	});
}

void UnifiedPlayer::broadcastPlay(
		int64 timestamp,
		crl::time hostTime,
		crl::time offset) {
}

void UnifiedPlayer::broadcastSetUnifiedPosition(int64 position) {
	_commanded = position;
	_playback.with([=](Playback &playback) {
		playback.setPosition(position);
	});
}

void UnifiedPlayer::broadcastDiscard(std::vector<PartRequest> &&requests) {
	_playback.with([
		requests = std::move(requests)
	](Playback &playback) mutable {
		playback.discard(std::move(requests));
	});
}

void UnifiedPlayer::reported(int64 position, bool playing) {
	if (playing && !_output) {
		const auto shared = _shared;
		auto pull = [=](int16 *samples, int frames, int channels) {
			shared->pull(samples, frames, channels);
		};
		_output.emplace(_playbackDeviceId.value(), std::move(pull));
	}
	if (position >= _commanded) {
		controller().updatePlayback(position, playing);
	}
}

} // namespace Calls::Broadcast
