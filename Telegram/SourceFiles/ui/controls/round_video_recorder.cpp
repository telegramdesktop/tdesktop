/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "ui/controls/round_video_recorder.h"

#include "base/concurrent_timer.h"
#include "base/debug_log.h"
#include "base/platform/base_platform_info.h"
#include "ffmpeg/ffmpeg_bytes_io_wrap.h"
#include "ffmpeg/ffmpeg_utility.h"
#include "lang/lang_keys.h"
#include "media/audio/media_audio_capture.h"
#include "media/media_video_encode.h"
#include "ui/controls/round_video_recorder_data.h"
#include "ui/image/image_prepare.h"
#include "ui/widgets/shadow.h"
#include "ui/abstract_button.h"
#include "ui/arc_angles.h"
#include "ui/dynamic_image.h"
#include "ui/painter.h"
#include "ui/qt_object_factory.h"
#include "ui/rp_widget.h"
#include "webrtc/webrtc_video_track.h"

#include "styles/style_chat.h"
#include "styles/style_chat_helpers.h"
#include "styles/style_chat_style.h"
#include "styles/style_history_view_voice_record_bar.h"
#include "styles/style_widgets.h"

#include <tgcalls/VideoCaptureInterface.h>

namespace Ui {
namespace {

constexpr auto kSide = 400;
constexpr auto kUpdateEach = crl::time(100);
constexpr auto kAudioFrequency = 48'000;
constexpr auto kAudioBitRate = 64 * 1024;
constexpr auto kMinDuration = crl::time(200);
constexpr auto kMaxDuration = 60 * crl::time(1000);
constexpr auto kAudioInitTimeout = 5 * crl::time(1000);
constexpr auto kVideoInitTimeout = 30 * crl::time(1000);
constexpr auto kBlurredSize = 64;
constexpr auto kMinithumbsPerSecond = 5;
constexpr auto kMinithumbsInRow = 16;
constexpr auto kFadeDuration = crl::time(150);
constexpr auto kShapeDuration = crl::time(460);
constexpr auto kSkipFrames = 8;
constexpr auto kMinScale = 0.7;
constexpr auto &kPlainLogoFrames = RoundVideoData::kLogoFrames;
constexpr auto kLogoSize = RoundVideoData::kLogoSize;
constexpr auto kLogoXShift = -10;
constexpr auto kLogoYShift = 10;
constexpr auto kOverlayOpacity = 0.1;
constexpr auto kOverlayOpaque = 1. - kOverlayOpacity;
constexpr auto kTextOpaque = 100;
constexpr auto kPreviewProgressSpan = arc::kFullLength / 10;
constexpr auto kPreviewProgressTrackOpacity = 0.2;

using namespace FFmpeg;

template <int Side>
[[nodiscard]] consteval auto CircleStarts() {
	static_assert(Side > 0 && Side % 2 == 0 && Side <= 32768);
	constexpr auto kCenter = Side / 2;
	constexpr auto kRadius = kCenter + 3;
	auto result = std::array<uint16_t, Side>();
	for (auto y = 0; y != Side; ++y) {
		const auto dy = y - kCenter;
		auto left = 0, right = kCenter;
		while (left != right) {
			const auto mid = (left + right) / 2;
			const auto dx = mid - kCenter;
			if (dx * dx + dy * dy > kRadius * kRadius) {
				left = mid + 1;
			} else {
				right = mid;
			}
		}
		result[y] = uint16_t(left);
	}
	return result;
}

constexpr auto kCircleStarts = CircleStarts<kSide>();

template <int Step, typename Callback>
void ForOutsideCircle(int y, Callback apply) {
	static_assert(Step == 1 || Step == 2);
	const auto left = int(kCircleStarts[y]);
	if (!left) {
		return;
	}
	// The horizontal segment [left, kSide - left] includes both endpoints.
	// Chroma at x takes its mask from luma at 2 * x.
	const auto end = (left + Step - 1) / Step;
	const auto start = (kSide - left) / Step + 1;
	for (auto x = 0; x < end; ++x) {
		apply(x);
	}
	for (auto x = start; x < kSide / Step; ++x) {
		apply(x);
	}
}

template <int Bias>
[[nodiscard]] consteval auto OverlayValues() {
	auto result = std::array<uint8_t, 256>();
	for (auto i = 0; i != 256; ++i) {
		result[i] = static_cast<uint8_t>(
			i * kOverlayOpacity + Bias * kOverlayOpaque);
	}
	return result;
}

constexpr auto kOverlayY = OverlayValues<16>();
constexpr auto kOverlayUV = OverlayValues<128>();

[[nodiscard]] int MinithumbSize() {
	const auto full = st::historySendSize.height();
	const auto margin = st::historyRecordWaveformBgMargins;
	const auto outer = full - margin.top() - margin.bottom();
	const auto inner = outer - 2 * st::msgWaveformMin;
	return inner * style::DevicePixelRatio();
}

[[nodiscard]] QImage CircularTextImage(
		const QString &text,
		int width,
		int height,
		int radius,
		float64 startAngle = 0.0,
		float64 endAngle = 360.0,
		const QColor &textColor = Qt::black,
		const QColor &bgColor = Qt::white,
		const QFont &font = QFont(),
		bool reverseDirection = false) {
	auto image = QImage(width, height, QImage::Format_ARGB32);
	image.fill(bgColor);

	auto painter = QPainter(&image);
	painter.setRenderHint(QPainter::Antialiasing, true);
	painter.setPen(textColor);
	painter.setFont(font);

	auto center = QPoint(width / 2, height / 2);
	painter.translate(center);

	if (endAngle < startAngle) {
		std::swap(startAngle, endAngle);
	}

	const auto startRad = float64(startAngle - 90) * M_PI / 180.0;
	const auto endRad = float64(endAngle - 90) * M_PI / 180.0;
	const auto angleRange = float64(endRad) - float64(startRad);

	const auto &metrics = QFontMetrics(font);

	for (auto i = 0; i < text.length(); ++i) {
		const auto ratio = (text.length() <= 1)
			? 0.5
			: reverseDirection
			? 1.0 - static_cast<float64>(i) / (text.length() - 1)
			: static_cast<float64>(i) / (text.length() - 1);

		const auto angle = startRad + ratio * angleRange;

		const auto x = radius * std::cos(angle);
		const auto y = radius * std::sin(angle);

		const auto degrees = (angle * 180.0 / M_PI) - 90;
		painter.save();
		painter.translate(x, y);
		painter.rotate(degrees);
		const auto offset = (i == text.length() - 1) ? 2. : 0.;
		painter.drawText(
			-metrics.horizontalAdvance(text[i]) / 2 + offset,
			metrics.ascent() / 2,
			QString(text[i]));
		painter.restore();
	}

	return image;
}

using PrecomputedLogo = std::array<std::array<float, kLogoSize>, kLogoSize>;
[[nodiscard]] const std::vector<PrecomputedLogo> &PrecomputedLogos() {
	static std::vector<PrecomputedLogo> precomputedLogos;

	if (!precomputedLogos.empty()) {
		return precomputedLogos;
	}
	constexpr auto kAntialiasRadius = 0.4;
	precomputedLogos.resize(kPlainLogoFrames.size());
	const auto antialiasFactor = 1.0
		/ (2. * kAntialiasRadius * kAntialiasRadius);

	for (auto index = size_t(0); index < kPlainLogoFrames.size(); ++index) {
		uint8_t logoFrame[kLogoSize][kLogoSize] = {{ 0 }};
		RoundVideoData::DecompressLogoRLEFrame(
			kPlainLogoFrames[index],
			logoFrame);

		for (auto y = 0; y < kLogoSize; ++y) {
			for (auto x = 0; x < kLogoSize; ++x) {
				auto blendedValue = 0.;
				auto weightSum = 0.;

				const auto minY = std::max(0, y - 1);
				const auto maxY = std::min(kLogoSize - 1, y + 1);
				const auto minX = std::max(0, x - 1);
				const auto maxX = std::min(kLogoSize - 1, x + 1);

				for (auto sampleY = minY; sampleY <= maxY; ++sampleY) {
					const auto dy = sampleY - y;
					for (auto sampleX = minX; sampleX <= maxX; ++sampleX) {
						const auto dx = sampleX - x;
						const auto distanceSq = dx * dx + dy * dy;
						const auto weight
							= std::exp(-distanceSq * antialiasFactor);

						blendedValue += logoFrame[sampleY][sampleX] * weight;
						weightSum += weight;
					}
				}

				precomputedLogos[index][y][x] = (weightSum > 0)
					? (blendedValue / weightSum)
					: 0;
			}
		}
	}
	return precomputedLogos;
}

void PaintProgressArc(
		QPainter &p,
		QRect inner,
		int stroke,
		int from,
		int length) {
	auto hq = PainterHighQualityEnabler(p);
	p.setPen(QPen(Qt::white, stroke, Qt::SolidLine, Qt::RoundCap));
	p.setBrush(Qt::NoBrush);
	const auto add = stroke * 3 / 2.;
	p.drawArc(
		QRectF(inner).marginsAdded({ add, add, add, add }),
		from,
		length);
}

[[nodiscard]] RoundVideoResult CutRoundVideo(
		const RoundVideoPartial &partial) {
	using Source = Media::Encode::VideoSource;
	const auto &video = partial.video;
	const auto from = partial.from;
	const auto till = partial.till;
	auto prefix = Media::Encode::Run({
		.source = Source{
			.bytes = video.content,
			.from = from,
			.till = till,
			.mode = Source::Mode::RoundVideoPrefix,
		},
	});
	auto minithumbs = QImage(
		video.minithumbs.size(),
		video.minithumbs.format());
	if (prefix.empty() || minithumbs.isNull()) {
		return {};
	}
	minithumbs.fill(Qt::transparent);
	const auto size = video.minithumbSize;
	const auto &times = video.minithumbTimes;
	auto minithumbTimes = std::vector<crl::time>();
	auto p = QPainter(&minithumbs);
	p.setCompositionMode(QPainter::CompositionMode_Source);
	const auto first = ranges::lower_bound(times, from);
	const auto last = ranges::lower_bound(times, till);
	for (auto i = first; i != last; ++i) {
		p.drawImage(
			RoundVideoMinithumbRect(int(minithumbTimes.size()), size),
			video.minithumbs,
			RoundVideoMinithumbRect(int(i - begin(times)), size));
		minithumbTimes.push_back(*i - from);
	}
	p.end();
	return {
		.content = std::move(prefix.bytes),
		.duration = till - from,
		.minithumbs = std::move(minithumbs),
		.minithumbTimes = std::move(minithumbTimes),
		.minithumbSize = size,
		.shapes = Data::CutVideoMessageShapes(video.shapes, from, till),
	};
}

[[nodiscard]] HistoryView::VideoMessageWeights ScaledShapeWeights(
		Data::VideoMessageShape shape,
		float64 scale) {
	auto result = HistoryView::VideoMessageShapeWeights(shape);
	for (auto &weight : result) {
		weight /= scale;
	}
	return result;
}

void PaintShapeChoice(
		QPainter &p,
		QRect cell,
		Data::VideoMessageShape shape,
		bool active,
		bool over,
		bool locked) {
	const auto scale = HistoryView::kVideoMessageShapedScale;
	const auto icon = st::historyRecordShapeIconSize;
	const auto stroke = st::historyRecordShapeIconStroke;
	const auto side = icon * scale;
	const auto center = QRectF(cell).center();
	auto hq = PainterHighQualityEnabler(p);
	if (active) {
		p.setPen(Qt::NoPen);
		p.setBrush(st::historyRecordVoiceFgActive);
	} else {
		p.setPen(QPen(
			over ? st::historyToDownFgOver : st::historyToDownFg,
			stroke));
		p.setBrush(Qt::NoBrush);
	}
	p.drawPath(HistoryView::VideoMessageOutline(
		ScaledShapeWeights(shape, scale),
		QRectF(center - QPointF(side, side) / 2., QSizeF(side, side))));
	if (!locked || shape == Data::VideoMessageShape::Circle) {
		return;
	}
	const auto &lock = st::emojiPremiumLock;
	const auto badge = lock.width() + 2 * st::lineWidth;
	const auto shift = icon / 2. / M_SQRT2;
	const auto rect = QRectF(
		center + QPointF(shift, -shift) - QPointF(badge, badge) / 2.,
		QSizeF(badge, badge));
	p.setPen(QPen(st::historyToDownBg, stroke));
	p.setBrush(st::premiumButtonBg2);
	p.drawEllipse(rect);
	lock.paintInCenter(p, rect);
}

void PaintClippedImage(
		QPainter &p,
		const QPainterPath &clip,
		QRect target,
		const QImage &image) {
	p.save();
	auto hq = PainterHighQualityEnabler(p);
	p.setClipPath(clip, Qt::IntersectClip);
	p.drawImage(target, image);
	p.restore();
}

} // namespace

QRect RoundVideoMinithumbRect(int index, int size) {
	return QRect(
		(index % kMinithumbsInRow) * size,
		(index / kMinithumbsInRow) * size,
		size,
		size);
}

class RoundVideoRecorder::Private final {
public:
	Private(crl::weak_on_queue<Private> weak, int minithumbSize);
	~Private();

	void push(
		int64 mcstimestamp,
		const QImage &frame,
		Data::VideoMessageShape shape);
	void push(const Media::Capture::Chunk &chunk);

	using Update = Media::Capture::Update;
	[[nodiscard]] rpl::producer<Update, Error> updated() const;

	[[nodiscard]] RoundVideoResult finish();
	void restart(RoundVideoPartial partial);

private:
	static constexpr auto kMaxStreams = 2;

	struct CopyContext {
		CopyContext();

		std::array<int64, kMaxStreams> lastPts = { 0 };
		std::array<int64, kMaxStreams> lastDts = { 0 };
	};

	void initEncoding();
	void initCircularTextAdd();
	void initMinithumbsCanvas();
	void maybeSaveMinithumb(
		not_null<AVFrame*> frame,
		const QImage &original,
		QRect crop);
	void maybeSaveShape(
		not_null<AVFrame*> frame,
		Data::VideoMessageShape shape);

	bool initVideo();
	bool initAudio();
	void notifyFinished();
	void deinitEncoding();
	void finishEncoding();
	void fail(Error error);
	void timeout();

	void encodeVideoFrame(
		int64 mcstimestamp,
		const QImage &frame,
		Data::VideoMessageShape shape);
	void encodeAudioFrame(const Media::Capture::Chunk &chunk);
	bool writeFrame(
		const FramePointer &frame,
		const CodecPointer &codec,
		AVStream *stream);

	void updateMaxLevel(const Media::Capture::Chunk &chunk);
	void updateResultDuration(int64 pts, AVRational timeBase);

	void mirrorYUV420P(not_null<AVFrame*> frame);
	void drawLogoOnYUV420P(not_null<AVFrame*> frame);

	[[nodiscard]] RoundVideoResult appendToPrevious(RoundVideoResult video);
	[[nodiscard]] static FormatPointer OpenInputContext(
		not_null<const QByteArray*> data,
		not_null<ReadBytesWrap*> wrap);
	[[nodiscard]] bool copyPackets(
		not_null<AVFormatContext*> input,
		not_null<AVFormatContext*> output,
		CopyContext &context,
		crl::time offset = 0);

	const crl::weak_on_queue<Private> _weak;

	FormatPointer _format;

	AVStream *_videoStream = nullptr;
	CodecPointer _videoCodec;
	FramePointer _videoFrame;
	SwscalePointer _swsContext;
	int64_t _videoPts = 0;

	// This is the first recorded frame timestamp in microseconds.
	int64_t _videoFirstTimestamp = -1;

	// Audio-related members
	AVStream *_audioStream = nullptr;
	CodecPointer _audioCodec;
	FramePointer _audioFrame;
	SwresamplePointer _swrContext;
	QByteArray _audioTail;
	int64_t _audioPts = 0;
	int _audioChannels = 0;

	// Those timestamps are in 'ms' used for sync between audio and video.
	crl::time _firstAudioChunkFinished = 0;
	crl::time _firstVideoFrameTime = 0;

	WriteBytesWrap _result;
	crl::time _resultDuration = 0;
	bool _finished = false;

	ushort _maxLevelSinceLastUpdate = 0;
	crl::time _lastUpdateDuration = 0;
	rpl::event_stream<Update, Error> _updates;
	std::optional<Error> _error;

	crl::time _minithumbNextTimestamp = 0;
	const int _minithumbSize = 0;
	std::vector<crl::time> _minithumbTimes;
	QImage _minithumbs;
	std::vector<Data::VideoMessageShapeChange> _shapes;

	crl::time _maxDuration = 0;
	RoundVideoResult _previous;

	ReadBytesWrap _forConcat1, _forConcat2;

	uint8_t _logoFrameCounter = 0;
	QRect _circularTextRect;
	std::vector<uint8_t> _circularTextAdd;

	base::ConcurrentTimer _timeoutTimer;

};

RoundVideoRecorder::Private::CopyContext::CopyContext() {
	ranges::fill(lastPts, std::numeric_limits<int64>::min());
	ranges::fill(lastDts, std::numeric_limits<int64>::min());
}

RoundVideoRecorder::Private::Private(
	crl::weak_on_queue<Private> weak,
	int minithumbSize)
: _weak(std::move(weak))
, _minithumbSize(minithumbSize)
, _maxDuration(kMaxDuration)
, _timeoutTimer(_weak, [=] { timeout(); }) {
	initEncoding();
	initCircularTextAdd();
	initMinithumbsCanvas();

	_timeoutTimer.callOnce(kAudioInitTimeout);
}

RoundVideoRecorder::Private::~Private() {
	finishEncoding();
}

void RoundVideoRecorder::Private::initEncoding() {
	_format = MakeWriteFormatPointer(
		static_cast<void*>(&_result),
		nullptr,
		&WriteBytesWrap::Write,
		&WriteBytesWrap::Seek,
		"mp4"_q);

	if (!initVideo()) {
		fail(Error::VideoInit);
		return;
	} else if (!initAudio()) {
		fail(Error::AudioInit);
		return;
	}

	const auto error = AvErrorWrap(avformat_write_header(
		_format.get(),
		nullptr));
	if (error) {
		LogError("avformat_write_header", error);
		fail(Error::Encoding);
	}
}

bool RoundVideoRecorder::Private::initVideo() {
	if (!_format) {
		return false;
	}

	auto videoCodec = avcodec_find_encoder_by_name("libopenh264");
	if (!videoCodec) {
		videoCodec = avcodec_find_encoder(AV_CODEC_ID_H264);
		if (!videoCodec) {
			LogError("avcodec_find_encoder", "AV_CODEC_ID_H264");
			return false;
		}
	}

	_videoStream = avformat_new_stream(_format.get(), videoCodec);
	if (!_videoStream) {
		LogError("avformat_new_stream", "libopenh264");
		return false;
	}

	_videoCodec = CodecPointer(avcodec_alloc_context3(videoCodec));
	if (!_videoCodec) {
		LogError("avcodec_alloc_context3", "libopenh264");
		return false;
	}

	_videoCodec->codec_id = videoCodec->id;
	_videoCodec->codec_type = AVMEDIA_TYPE_VIDEO;
	_videoCodec->width = kSide;
	_videoCodec->height = kSide;
	Media::Encode::SetupRoundVideoEncoder(_videoCodec.get());

	auto error = AvErrorWrap(avcodec_open2(
		_videoCodec.get(),
		videoCodec,
		nullptr));
	if (error) {
		LogError("avcodec_open2", error, "libopenh264");
		return false;
	}

	error = AvErrorWrap(avcodec_parameters_from_context(
		_videoStream->codecpar,
		_videoCodec.get()));
	if (error) {
		LogError("avcodec_parameters_from_context", error, "libopenh264");
		return false;
	}
	_videoStream->time_base = AVRational{
		1,
		Media::Encode::kRoundVideoTimescale,
	};

	_videoFrame = MakeFramePointer();
	if (!_videoFrame) {
		return false;
	}

	_videoFrame->format = _videoCodec->pix_fmt;
	_videoFrame->width = _videoCodec->width;
	_videoFrame->height = _videoCodec->height;

	error = AvErrorWrap(av_frame_get_buffer(_videoFrame.get(), 0));
	if (error) {
		LogError("av_frame_get_buffer", error, "libopenh264");
		return false;
	}

	return true;
}

bool RoundVideoRecorder::Private::initAudio() {
	if (!_format) {
		return false;
	}

	const auto audioCodec = avcodec_find_encoder(AV_CODEC_ID_AAC);
	if (!audioCodec) {
		LogError("avcodec_find_encoder", "AAC");
		return false;
	}

	_audioStream = avformat_new_stream(_format.get(), audioCodec);
	if (!_audioStream) {
		LogError("avformat_new_stream", "AAC");
		return false;
	}

	_audioCodec = CodecPointer(avcodec_alloc_context3(audioCodec));
	if (!_audioCodec) {
		LogError("avcodec_alloc_context3", "AAC");
		return false;
	}

	_audioChannels = 1;
	_audioCodec->sample_fmt = AV_SAMPLE_FMT_FLTP;
	_audioCodec->bit_rate = kAudioBitRate;
	_audioCodec->sample_rate = kAudioFrequency;
	_audioCodec->ch_layout = AV_CHANNEL_LAYOUT_MONO;

	auto error = AvErrorWrap(avcodec_open2(
		_audioCodec.get(),
		audioCodec,
		nullptr));
	if (error) {
		LogError("avcodec_open2", error, "AAC");
		return false;
	}

	error = AvErrorWrap(avcodec_parameters_from_context(
		_audioStream->codecpar,
		_audioCodec.get()));
	if (error) {
		LogError("avcodec_parameters_from_context", error, "AAC");
		return false;
	}

	_swrContext = MakeSwresamplePointer(
		&_audioCodec->ch_layout,
		AV_SAMPLE_FMT_S16,
		_audioCodec->sample_rate,
		&_audioCodec->ch_layout,
		_audioCodec->sample_fmt,
		_audioCodec->sample_rate,
		&_swrContext);
	if (!_swrContext) {
		return false;
	}

	_audioFrame = MakeFramePointer();
	if (!_audioFrame) {
		return false;
	}

	_audioFrame->nb_samples = _audioCodec->frame_size;
	_audioFrame->format = _audioCodec->sample_fmt;
	_audioFrame->sample_rate = _audioCodec->sample_rate;
	av_channel_layout_copy(&_audioFrame->ch_layout, &_audioCodec->ch_layout);

	error = AvErrorWrap(av_frame_get_buffer(_audioFrame.get(), 0));
	if (error) {
		LogError("av_frame_get_buffer", error, "AAC");
		return false;
	}

	return true;
}

void RoundVideoRecorder::Private::finishEncoding() {
	if (_format
		&& writeFrame(nullptr, _videoCodec, _videoStream)
		&& writeFrame(nullptr, _audioCodec, _audioStream)) {
		const auto error = AvErrorWrap(av_write_trailer(_format.get()));
		if (error) {
			LogError("av_write_trailer", error);
			fail(Error::Encoding);
		}
	}
	deinitEncoding();
}

auto RoundVideoRecorder::Private::updated() const
-> rpl::producer<Update, Error> {
	if (_error) {
		return rpl::fail<Update>(*_error);
	}
	return _updates.events();
}

RoundVideoResult RoundVideoRecorder::Private::finish() {
	if (!_format) {
		return {};
	}
	finishEncoding();
	auto result = appendToPrevious({
		.content = base::take(_result.content),
		.duration = base::take(_resultDuration),
		//.waveform = {},
		.minithumbs = base::take(_minithumbs),
		.minithumbTimes = base::take(_minithumbTimes),
		.minithumbSize = _minithumbSize,
		.shapes = base::take(_shapes),
	});
	if (result.duration < kMinDuration) {
		return {};
	}
	return result;
}

RoundVideoResult RoundVideoRecorder::Private::appendToPrevious(
		RoundVideoResult video) {
	if (!_previous.duration) {
		return video;
	}
	const auto cleanup = gsl::finally([&] {
		_forConcat1 = {};
		_forConcat2 = {};
		deinitEncoding();
	});

	auto input1 = OpenInputContext(&_previous.content, &_forConcat1);
	auto input2 = OpenInputContext(&video.content, &_forConcat2);
	if (!input1 || !input2) {
		if (!video.shapes.empty()) {
			video.shapes = Data::CutVideoMessageShapes(
				video.shapes,
				_previous.duration,
				video.shapes.back().position + 1);
		}
		return video;
	} else if (input2->nb_streams > input1->nb_streams) {
		fail(Error::Encoding);
		return {};
	}

	auto output = MakeWriteFormatPointer(
		static_cast<void*>(&_result),
		nullptr,
		&WriteBytesWrap::Write,
		&WriteBytesWrap::Seek,
		"mp4"_q);

	for (auto i = 0; i != input1->nb_streams; ++i) {
		AVStream *inStream = input1->streams[i];
		AVStream *outStream = avformat_new_stream(output.get(), nullptr);
		if (!outStream) {
			LogError("avformat_new_stream");
			fail(Error::Encoding);
			return {};
		}
		const auto error = AvErrorWrap(avcodec_parameters_copy(
			outStream->codecpar,
			inStream->codecpar));
		if (error) {
			LogError("avcodec_parameters_copy", error);
			fail(Error::Encoding);
			return {};
		}
		outStream->time_base = inStream->time_base;
	}

	const auto offset = _previous.duration;
	auto context = CopyContext();
	auto error = AvErrorWrap(avformat_write_header(
		output.get(),
		nullptr));
	if (error) {
		LogError("avformat_write_header", error);
		fail(Error::Encoding);
		return {};
	} else if (!copyPackets(input1.get(), output.get(), context)
		|| !copyPackets(input2.get(), output.get(), context, offset)) {
		return {};
	}
	error = AvErrorWrap(av_write_trailer(output.get()));
	if (error) {
		LogError("av_write_trailer", error);
		fail(Error::Encoding);
		return {};
	}
	video.content = base::take(_result.content);
	video.duration += _previous.duration;
	return video;
}

FormatPointer RoundVideoRecorder::Private::OpenInputContext(
		not_null<const QByteArray*> data,
		not_null<ReadBytesWrap*> wrap) {
	*wrap = ReadBytesWrap{
		.size = data->size(),
		.data = reinterpret_cast<const uchar*>(data->constData()),
	};
	return MakeFormatPointer(
		wrap.get(),
		&ReadBytesWrap::Read,
		nullptr,
		&ReadBytesWrap::Seek);
}

bool RoundVideoRecorder::Private::copyPackets(
		not_null<AVFormatContext*> input,
		not_null<AVFormatContext*> output,
		CopyContext &context,
		crl::time offset) {
	auto packetWrap = Packet();
	auto &packet = packetWrap.fields();

	auto offsets = std::array<int64, kMaxStreams>{ 0 };
	while (av_read_frame(input, &packet) >= 0) {
		const auto index = packet.stream_index;
		Assert(index >= 0 && index < kMaxStreams);
		Assert(index < output->nb_streams);

		if (offset) {
			auto &scaled = offsets[index];
			if (!scaled) {
				scaled = av_rescale_q(
					offset,
					AVRational{ 1, 1000 },
					input->streams[index]->time_base);
			}
			if (packet.pts != AV_NOPTS_VALUE) {
				packet.pts += scaled;
			}
			if (packet.dts != AV_NOPTS_VALUE) {
				packet.dts += scaled;
			}
		}

		if (packet.pts <= context.lastPts[index]) {
			packet.pts = context.lastPts[index] + 1;
		}
		context.lastPts[index] = packet.pts;

		if (packet.dts <= context.lastDts[index]) {
			packet.dts = context.lastDts[index] + 1;
		}
		context.lastDts[index] = packet.dts;

		const auto error = AvErrorWrap(av_interleaved_write_frame(
			output,
			&packet));
		if (error) {
			LogError("av_interleaved_write_frame", error);
			av_packet_unref(&packet);
			return false;
		}
		av_packet_unref(&packet);
	}
	return true;
}

void RoundVideoRecorder::Private::restart(RoundVideoPartial partial) {
	if (_format) {
		return;
	} else if (_maxDuration <= 0) {
		notifyFinished();
		return;
	}
	_previous = std::move(partial.video);
	_minithumbs = std::move(_previous.minithumbs);
	_minithumbTimes = std::move(_previous.minithumbTimes);
	_shapes = std::move(_previous.shapes);
	Assert(_minithumbSize == _previous.minithumbSize);
	_maxDuration = kMaxDuration - _previous.duration;
	_minithumbNextTimestamp = 0;
	_finished = false;
	initEncoding();
	_timeoutTimer.callOnce(kAudioInitTimeout);
}

void RoundVideoRecorder::Private::fail(Error error) {
	deinitEncoding();
	if (!_error) {
		_error = error;
	}
	_updates.fire_error_copy(error);
}

void RoundVideoRecorder::Private::timeout() {
	if (!_firstAudioChunkFinished) {
		fail(Error::AudioTimeout);
	} else if (!_firstVideoFrameTime) {
		fail(Error::VideoTimeout);
	}
}

void RoundVideoRecorder::Private::deinitEncoding() {
	_swsContext = nullptr;
	_videoCodec = nullptr;
	_videoStream = nullptr;
	_videoFrame = nullptr;
	_swrContext = nullptr;
	_audioCodec = nullptr;
	_audioStream = nullptr;
	_audioFrame = nullptr;
	_format = nullptr;

	_videoFirstTimestamp = -1;
	_videoPts = 0;
	_audioTail = QByteArray();
	_audioPts = 0;
	_audioChannels = 0;

	_firstAudioChunkFinished = 0;
	_firstVideoFrameTime = 0;

	_result.offset = 0;

	_maxLevelSinceLastUpdate = 0;
	_lastUpdateDuration = 0;
}

void RoundVideoRecorder::Private::push(
		int64 mcstimestamp,
		const QImage &frame,
		Data::VideoMessageShape shape) {
	if (!_format || _finished) {
		return;
	} else if (!_firstAudioChunkFinished) {
		// Skip frames while we didn't start receiving audio.
		return;
	} else if (!_firstVideoFrameTime) {
		_firstVideoFrameTime = crl::now();
	}
	encodeVideoFrame(mcstimestamp, frame, shape);
}

void RoundVideoRecorder::Private::push(const Media::Capture::Chunk &chunk) {
	if (!_format || _finished) {
		return;
	} else if (!_firstVideoFrameTime) {
		if (!_firstAudioChunkFinished) {
			_timeoutTimer.callOnce(kVideoInitTimeout);
		}
		_firstAudioChunkFinished = chunk.finished;
		return;
	}
	// We get a chunk roughly every 50ms and need to encode it interleaved.
	encodeAudioFrame(chunk);
}

void RoundVideoRecorder::Private::encodeVideoFrame(
		int64 mcstimestamp,
		const QImage &frame,
		Data::VideoMessageShape shape) {
	Expects(!_finished);

	if (_videoFirstTimestamp == -1) {
		_videoFirstTimestamp = mcstimestamp;
	}
	const auto fwidth = frame.width();
	const auto fheight = frame.height();
	const auto fmin = std::min(fwidth, fheight);
	const auto fx = (fwidth > fheight) ? (fwidth - fheight) / 2 : 0;
	const auto fy = (fwidth < fheight) ? (fheight - fwidth) / 2 : 0;
	const auto crop = QRect(fx, fy, fmin, fmin);

	_swsContext = MakeSwscalePointer(
		QSize(fmin, fmin),
		AV_PIX_FMT_BGRA,
		QSize(kSide, kSide),
		AV_PIX_FMT_YUV420P,
		&_swsContext);
	if (!_swsContext) {
		fail(Error::Encoding);
		return;
	}

	const auto cdata = frame.constBits()
		+ (frame.bytesPerLine() * fy)
		+ (fx * frame.depth() / 8);

	const uint8_t *srcSlice[AV_NUM_DATA_POINTERS] = { cdata, nullptr };
	int srcStride[AV_NUM_DATA_POINTERS] = { int(frame.bytesPerLine()), 0 };

	sws_scale(
		_swsContext.get(),
		srcSlice,
		srcStride,
		0,
		fmin,
		_videoFrame->data,
		_videoFrame->linesize);

	mirrorYUV420P(_videoFrame.get());
	drawLogoOnYUV420P(_videoFrame.get());

	_videoFrame->pts = mcstimestamp - _videoFirstTimestamp;
	if (_videoFrame->pts >= _maxDuration * int64(1000)) {
		notifyFinished();
		return;
	}
	maybeSaveShape(_videoFrame.get(), shape);
	maybeSaveMinithumb(_videoFrame.get(), frame, crop);
	writeFrame(_videoFrame, _videoCodec, _videoStream);
}

void RoundVideoRecorder::Private::maybeSaveMinithumb(
		not_null<AVFrame*> frame,
		const QImage &original,
		QRect crop) {
	const auto cell = RoundVideoMinithumbRect(
		int(_minithumbTimes.size()),
		_minithumbSize);
	if (frame->pts < _minithumbNextTimestamp * 1000
		|| !_minithumbs.rect().contains(cell)) {
		return;
	}
	_minithumbNextTimestamp += crl::time(1000) / kMinithumbsPerSecond;
	const auto perline = original.bytesPerLine();
	const auto perpixel = original.depth() / 8;
	const auto cropped = QImage(
		original.constBits() + (crop.y() * perline) + (crop.x() * perpixel),
		crop.width(),
		crop.height(),
		perline,
		original.format()
	).scaled(
		_minithumbSize,
		_minithumbSize,
		Qt::IgnoreAspectRatio,
		Qt::SmoothTransformation);

	const auto fromPerLine = cropped.bytesPerLine();
	auto from = cropped.constBits();
	const auto toPerLine = _minithumbs.bytesPerLine();
	const auto toPerPixel = _minithumbs.depth() / 8;
	const auto copy = _minithumbSize * toPerPixel;
	auto to = _minithumbs.bits()
		+ (cell.y() * toPerLine)
		+ (cell.x() * toPerPixel);

	Assert(toPerPixel == perpixel);
	for (auto y = 0; y != _minithumbSize; ++y) {
		Assert(to + copy - _minithumbs.constBits()
			<= _minithumbs.bytesPerLine() * _minithumbs.height());
		memcpy(to, from, copy);
		from += fromPerLine;
		to += toPerLine;
	}
	_minithumbTimes.push_back(_previous.duration + frame->pts / 1000);
}

void RoundVideoRecorder::Private::maybeSaveShape(
		not_null<AVFrame*> frame,
		Data::VideoMessageShape shape) {
	using Shape = Data::VideoMessageShape;
	const auto count = int(_shapes.size());
	const auto current = count ? _shapes.back().shape : Shape::Circle;
	if (shape == current) {
		return;
	}
	const auto pts = av_rescale_q(
		frame->pts,
		_videoCodec->time_base,
		_videoStream->time_base);
	const auto position = _previous.duration
		+ PtsToTime(pts, _videoStream->time_base);
	if (!count || _shapes.back().position < position) {
		_shapes.push_back({ .position = position, .shape = shape });
		return;
	}
	const auto before = (count > 1)
		? _shapes[count - 2].shape
		: Shape::Circle;
	if (shape == before) {
		_shapes.pop_back();
	} else {
		_shapes.back().shape = shape;
	}
}

void RoundVideoRecorder::Private::initCircularTextAdd() {
	constexpr auto kCircularTextRadius = kSide / 2 + 17;
	constexpr auto kCircularTextStartAngle = 125;
	constexpr auto kCircularTextEndAngle = 145;
	constexpr auto kCircularTextPixelSize = 14;
	auto font = QFont(st::roundVideoFont);
	font.setPixelSize(kCircularTextPixelSize);
	const auto image = CircularTextImage(
		u"Telegram"_q.toUpper(),
		kSide,
		kSide,
		kCircularTextRadius,
		kCircularTextStartAngle,
		kCircularTextEndAngle,
		Qt::white,
		Qt::transparent,
		font,
		true);
	auto left = kSide, top = kSide, right = 0, bottom = 0;
	for (auto y = 0; y != kSide; ++y) {
		const auto row = reinterpret_cast<const QRgb*>(
			image.constScanLine(y));
		for (auto x = 0; x != kSide; ++x) {
			if (qAlpha(row[x])) {
				left = std::min(left, x);
				right = std::max(right, x + 1);
				top = std::min(top, y);
				bottom = std::max(bottom, y + 1);
			}
		}
	}
	_circularTextRect = (left < right)
		? QRect(left, top, right - left, bottom - top)
		: QRect();
	_circularTextAdd.resize(
		_circularTextRect.width() * _circularTextRect.height());
	auto to = _circularTextAdd.data();
	for (auto y = top; y < bottom; ++y) {
		const auto from = reinterpret_cast<const QRgb*>(
			image.constScanLine(y));
		for (auto x = left; x < right; ++x) {
			*to++ = uint8_t(qAlpha(from[x]) * kTextOpaque / 255);
		}
	}
}

void RoundVideoRecorder::Private::initMinithumbsCanvas() {
	const auto width = kMinithumbsInRow * _minithumbSize;
	const auto seconds = (kMaxDuration + 999) / 1000;
	const auto persecond = kMinithumbsPerSecond;
	const auto frames = (seconds + persecond - 1) * persecond;
	const auto rows = (frames + kMinithumbsInRow - 1) / kMinithumbsInRow;
	const auto height = rows * _minithumbSize;
	_minithumbs = QImage(width, height, QImage::Format_ARGB32_Premultiplied);
}

void RoundVideoRecorder::Private::mirrorYUV420P(not_null<AVFrame*> frame) {
	for (auto p = 0; p < 3; ++p) {
		const auto size = p ? (kSide / 2) : kSide;
		const auto linesize = _videoFrame->linesize[p];
		auto data = _videoFrame->data[p];
		for (auto y = 0; y != size; ++y) {
			auto left = data + y * linesize;
			auto right = left + size - 1;
			while (left < right) {
				std::swap(*left++, *right--);
			}
		}
	}
}

void RoundVideoRecorder::Private::drawLogoOnYUV420P(
		not_null<AVFrame*> frame) {
	Expects(frame->width == kSide && frame->height == kSide);
	const auto width = frame->width;
	const auto height = frame->height;

	const auto logoBottom = height - kLogoSize + kLogoYShift;
	const auto logoStartX = std::max(kLogoXShift, 0);
	const auto logoEndX = std::min(kLogoXShift + kLogoSize, width);
	const auto logoStartY = logoBottom;
	const auto logoEndY = logoBottom + kLogoSize;

	const auto &currentLogo = PrecomputedLogos()[_logoFrameCounter];
	_logoFrameCounter = (_logoFrameCounter + 1) % kPlainLogoFrames.size();

	auto yData = frame->data[0];
	const auto ySkip = frame->linesize[0] - width;

	const auto uvWidth = width / 2;
	auto uData = frame->data[1];
	auto vData = frame->data[2];
	const auto uvSkip = frame->linesize[1] - uvWidth;

	for (auto y = 0; y < height; ++y) {
		ForOutsideCircle<1>(y, [&](int x) {
			yData[x] = kOverlayY[yData[x]];
		});
		if (y >= logoStartY && y < logoEndY) {
			const auto logoY = y - logoBottom;
			for (auto x = logoStartX; x < logoEndX; ++x) {
				const auto blendedValue = currentLogo[x - kLogoXShift][logoY];
				if (blendedValue > 0) {
					const auto logoFactor = blendedValue / 255.0f;
					yData[x] = static_cast<uint8_t>(yData[x] * (1 - logoFactor)
						+ 255 * logoFactor);
				}
			}
		}
		const auto &rect = _circularTextRect;
		if (y >= rect.top() && y <= rect.bottom()) {
			const auto text = _circularTextAdd.data()
				+ (y - rect.top()) * rect.width();
			for (auto x = rect.left(); x <= rect.right(); ++x) {
				yData[x] = std::min(yData[x] + int(text[x - rect.left()]), 255);
			}
		}
		yData += width + ySkip;

		if (y % 2 == 0) {
			ForOutsideCircle<2>(y, [&](int x) {
				uData[x] = kOverlayUV[uData[x]];
				vData[x] = kOverlayUV[vData[x]];
			});
			uData += uvWidth + uvSkip;
			vData += uvWidth + uvSkip;
		}
	}
}

void RoundVideoRecorder::Private::encodeAudioFrame(
		const Media::Capture::Chunk &chunk) {
	Expects(!_finished);

	updateMaxLevel(chunk);

	if (_audioTail.isEmpty()) {
		_audioTail = chunk.samples;
	} else {
		_audioTail.append(chunk.samples);
	}

	const auto inSamples = int(_audioTail.size() / sizeof(int16_t));
	const auto inData = reinterpret_cast<const uint8_t*>(
		_audioTail.constData());
	auto samplesProcessed = 0;

	while (samplesProcessed + _audioCodec->frame_size <= inSamples) {
		const auto remainingSamples = inSamples - samplesProcessed;
		auto outSamples = int(av_rescale_rnd(
			swr_get_delay(_swrContext.get(), kAudioFrequency) + remainingSamples,
			_audioCodec->sample_rate,
			kAudioFrequency,
			AV_ROUND_UP));

		// Ensure we don't exceed the frame's capacity
		outSamples = std::min(outSamples, _audioCodec->frame_size);

		const auto process = std::min(remainingSamples, outSamples);
		auto dataptr = inData + samplesProcessed * sizeof(int16_t);
		auto error = AvErrorWrap(swr_convert(
			_swrContext.get(),
			_audioFrame->data,
			outSamples,
			&dataptr,
			process));

		if (error) {
			LogError("swr_convert", error);
			fail(Error::Encoding);
			return;
		}

		// Update the actual number of samples in the frame
		_audioFrame->nb_samples = error.code();

		_audioFrame->pts = _audioPts;
		_audioPts += _audioFrame->nb_samples;
		if (_audioPts >= _maxDuration * int64(kAudioFrequency) / 1000) {
			notifyFinished();
			return;
		} else if (!writeFrame(_audioFrame, _audioCodec, _audioStream)) {
			return;
		}

		samplesProcessed += process;
	}
	const auto left = inSamples - samplesProcessed;
	if (left > 0) {
		memmove(_audioTail.data(), _audioTail.data() + samplesProcessed * sizeof(int16_t), left * sizeof(int16_t));
		_audioTail.resize(left * sizeof(int16_t));
	} else {
		_audioTail.clear();
	}
}

void RoundVideoRecorder::Private::notifyFinished() {
	_finished = true;
	_updates.fire({
		.samples = int((_previous.duration + _resultDuration) * 48),
		.level = base::take(_maxLevelSinceLastUpdate),
		.finished = true,
	});
}

bool RoundVideoRecorder::Private::writeFrame(
		const FramePointer &frame,
		const CodecPointer &codec,
		AVStream *stream) {
	_timeoutTimer.cancel();

	if (frame) {
		updateResultDuration(frame->pts, codec->time_base);
	}

	auto error = AvErrorWrap(avcodec_send_frame(codec.get(), frame.get()));
	if (error) {
		LogError("avcodec_send_frame", error);
		fail(Error::Encoding);
		return false;
	}

	auto pkt = av_packet_alloc();
	const auto guard = gsl::finally([&] {
		av_packet_free(&pkt);
	});
	while (true) {
		error = AvErrorWrap(avcodec_receive_packet(codec.get(), pkt));
		if (error.code() == AVERROR(EAGAIN)) {
			return true; // Need more input
		} else if (error.code() == AVERROR_EOF) {
			return true; // Encoding finished
		} else if (error) {
			LogError("avcodec_receive_packet", error);
			fail(Error::Encoding);
			return false;
		}

		pkt->stream_index = stream->index;
		av_packet_rescale_ts(pkt, codec->time_base, stream->time_base);
		// The last picture needs a duration to stay inside the MP4 edit list.
		if (stream == _videoStream && !pkt->duration) {
			pkt->duration = 1;
		}

		updateResultDuration(pkt->pts, stream->time_base);

		error = AvErrorWrap(av_interleaved_write_frame(_format.get(), pkt));
		if (error) {
			LogError("av_interleaved_write_frame", error);
			fail(Error::Encoding);
			return false;
		}
	}

	return true;
}

void RoundVideoRecorder::Private::updateMaxLevel(
		const Media::Capture::Chunk &chunk) {
	const auto &list = chunk.samples;
	const auto samples = int(list.size() / sizeof(ushort));
	const auto data = reinterpret_cast<const ushort*>(list.constData());
	for (const auto value : gsl::make_span(data, samples)) {
		accumulate_max(_maxLevelSinceLastUpdate, value);
	}
}

void RoundVideoRecorder::Private::updateResultDuration(
		int64 pts,
		AVRational timeBase) {
	accumulate_max(_resultDuration, PtsToTimeCeil(pts, timeBase));

	const auto initial = !_lastUpdateDuration;
	if (initial) {
		accumulate_max(_resultDuration, crl::time(1));
	}
	if (initial || (_lastUpdateDuration + kUpdateEach < _resultDuration)) {
		_lastUpdateDuration = _resultDuration;
		_updates.fire({
			.samples = int((_previous.duration + _resultDuration) * 48),
			.level = base::take(_maxLevelSinceLastUpdate),
		});
	}
}

RoundVideoRecorder::RoundVideoRecorder(
	RoundVideoRecorderDescriptor &&descriptor)
: _descriptor(std::move(descriptor))
, _gradientBg(QColor(255, 255, 255, 0))
, _gradientFg(QColor(255, 255, 255, 48))
, _gradient(
	_gradientBg.color(),
	_gradientFg.color(),
	[=] { _preview->update(); })
, _preview(std::make_unique<RpWidget>(_descriptor.container))
, _private(MinithumbSize())
, _progressAnimation([=](crl::time now) {
	return progressAnimationCallback(now);
}) {
	setup();
}

RoundVideoRecorder::~RoundVideoRecorder() = default;

Fn<void(Media::Capture::Chunk)> RoundVideoRecorder::audioChunkProcessor() {
	return [weak = _private.weak()](Media::Capture::Chunk chunk) {
		weak.with([copy = std::move(chunk)](Private &that) {
			that.push(copy);
		});
	};
}

rpl::producer<QImage> RoundVideoRecorder::placeholderUpdates() const {
	return _placeholderUpdates.events();
}

rpl::producer<bool> RoundVideoRecorder::shapesShownValue() const {
	if (!_shapeChooser) {
		return rpl::single(false);
	}
	return _shapeChooser->shownValue();
}

int RoundVideoRecorder::previewSize() const {
	return _side;
}

auto RoundVideoRecorder::updated() -> rpl::producer<Update, Error> {
	return _private.producer_on_main([](const Private &that) {
		return that.updated();
	}) | rpl::before_next(crl::guard(this, [=](const Update &update) {
		const auto progress = (update.samples * crl::time(1000))
			/ float64(kAudioFrequency * kMaxDuration);
		progressTo(progress);
	}));
}

void RoundVideoRecorder::hide(Fn<void(RoundVideoResult)> done) {
	if (const auto onstack = _descriptor.hiding) {
		onstack(this);
	}
	const auto chooserShown = _shapeChooser && !_shapeChooser->isHidden();
	pause(std::move(done));
	if (chooserShown) {
		_shapeChooser->show();
	}
	fade(false);
}

void RoundVideoRecorder::progressTo(float64 progress) {
	if (_progress == progress || _paused) {
		return;
	} else if (_progressReceived) {
		_progressShown.start(progress);
		_progressDuration = (kUpdateEach * 11 / 10) * anim::SlowMultiplier();
		_progressAnimation.start();
	} else {
		_progressReceived = true;
		_progressAnimation.stop();
		_progressShown = anim::value(progress, progress);
		_fadeContentAnimation.start(
			[=] { _preview->update(); },
			0.,
			1.,
			kFadeDuration);
	}
	_progress = progress;
	_preview->update();
}

bool RoundVideoRecorder::progressAnimationCallback(crl::time now) {
	const auto time = now - _progressAnimation.started();
	const auto dt = anim::Disabled()
		? 1.
		: (time / float64(_progressDuration));
	if (dt >= 1.) {
		_progressShown.finish();
	} else {
		_progressShown.update(dt, anim::linear);
	}
	_preview->update();
	return (dt < 1.);
}

void RoundVideoRecorder::preparePlaceholder(const QImage &placeholder) {
	const auto ratio = style::DevicePixelRatio();
	const auto full = QSize(_side, _side) * ratio;
	auto scaled = (placeholder.isNull()
		? QImage(u":/gui/art/round_placeholder.jpg"_q)
		: placeholder).scaled(
			full,
			Qt::KeepAspectRatio,
			Qt::SmoothTransformation);
	_framePlaceholder = _descriptor.shapesAllowed
		? std::move(scaled)
		: Images::Circle(std::move(scaled));
	_framePlaceholder.setDevicePixelRatio(ratio);
}

void RoundVideoRecorder::prepareFrame(bool blurred) {
	if (_frameOriginal.isNull()) {
		return;
	} else if (!blurred) {
		if (_preparedIndex == _lastAddedIndex) {
			return;
		}
		_preparedIndex = _lastAddedIndex;
	}

	const auto owidth = _frameOriginal.width();
	const auto oheight = _frameOriginal.height();
	const auto omin = std::min(owidth, oheight);
	const auto ox = (owidth > oheight) ? (owidth - oheight) / 2 : 0;
	const auto oy = (owidth < oheight) ? (oheight - owidth) / 2 : 0;
	const auto from = QRect(ox, oy, omin, omin);
	const auto bytesPerLine = _frameOriginal.bytesPerLine();
	const auto depth = _frameOriginal.depth() / 8;
	const auto shift = (bytesPerLine * from.y()) + (from.x() * depth);
	auto copy = QImage(
		_frameOriginal.constBits() + shift,
		omin, omin,
		bytesPerLine,
		_frameOriginal.format());

	const auto ratio = style::DevicePixelRatio();
	if (blurred) {
		static constexpr auto kRadius = 16;
		auto image = Images::BlurLargeImage(
			copy.scaled(
				QSize(kBlurredSize, kBlurredSize),
				Qt::KeepAspectRatio,
				Qt::FastTransformation),
			kRadius).flipped(Qt::Horizontal);
		preparePlaceholder(image);
		_placeholderUpdates.fire(std::move(image));
	} else {
		auto scaled = copy.scaled(
			QSize(_side, _side) * ratio,
			Qt::KeepAspectRatio,
			Qt::SmoothTransformation).flipped(Qt::Horizontal);
		_framePrepared = _shapeChanges
			? std::move(scaled)
			: Images::Circle(std::move(scaled));
		_framePrepared.setDevicePixelRatio(ratio);
	}
}

void RoundVideoRecorder::createImages() {
	const auto ratio = style::DevicePixelRatio();
	preparePlaceholder(_descriptor.placeholder);

	const auto side = _side + 2 * _extent;
	_shadow = QImage(
		QSize(side, side) * ratio,
		QImage::Format_ARGB32_Premultiplied);
	_shadow.fill(Qt::transparent);
	_shadow.setDevicePixelRatio(ratio);

	auto sp = QPainter(&_shadow);
	auto shq = PainterHighQualityEnabler(sp);

	QRadialGradient gradient(
		QPointF(_extent + _side / 2, _extent + _side / 2),
		_side / 2 + _extent);
	gradient.setColorAt(0, QColor(0, 0, 0, 128));
	gradient.setColorAt(0.8, QColor(0, 0, 0, 64));
	gradient.setColorAt(1, QColor(0, 0, 0, 0));

	sp.setPen(Qt::NoPen);
	sp.fillRect(0, 0, side, side, gradient);
	sp.end();
}

void RoundVideoRecorder::setup() {
	const auto raw = _preview.get();

	_side = style::ConvertScale(kSide * 3 / 4);
	_progressStroke = st::radialLine;
	_extent = _progressStroke * 8;
	createImages();
	if (_descriptor.shapesAllowed) {
		setupShapes();
	}

	_descriptor.container->sizeValue(
	) | rpl::on_next([=](QSize outer) {
		const auto side = _side + 2 * _extent;
		const auto chooser = _shapeChooser.get();
		if (!chooser) {
			raw->setGeometry(
				style::centerrect(
					QRect(QPoint(), outer),
					QRect(0, 0, side, side)));
			return;
		}
		const auto extend = BoxShadow::ExtendFor(st::defaultBoxShadow);
		const auto pill = chooser->rect().marginsRemoved(extend);
		const auto group = side + pill.height();
		const auto top = std::min(
			(outer.height() - group) / 2,
			(outer.height()
				- group
				- st::historySendSize.height()
				- extend.bottom()));
		raw->setGeometry((outer.width() - side) / 2, top, side, side);
		chooser->move(
			(outer.width() - pill.width()) / 2 - extend.left(),
			top + side - extend.top());
	}, raw->lifetime());

	const auto paintPlaceholder = [=](
			QPainter &p,
			QRect inner,
			const HistoryView::VideoMessageWeights *outline) {
		if (outline || _descriptor.shapesAllowed) {
			auto path = QPainterPath();
			if (outline) {
				path = HistoryView::VideoMessageOutline(*outline, inner);
			} else {
				path.addEllipse(QRectF(inner));
			}
			PaintClippedImage(p, path, inner, _framePlaceholder);
		} else {
			p.drawImage(inner, _framePlaceholder);
		}
		if (_paused) {
			return;
		}

		_gradient.startFrame(
			0,
			raw->width(),
			raw->width() * 2 / 3);
		_gradient.paint([&](const Ui::PathShiftGradient::Background &b) {
			if (!v::is<QLinearGradient*>(b)) {
				return true;
			}
			auto hq = PainterHighQualityEnabler(p);
			const auto gradient = v::get<QLinearGradient*>(b);

			auto copy = *gradient;
			auto stops = copy.stops();
			for (auto &pair : stops) {
				if (pair.second.alpha() > 0) {
					pair.second.setAlpha(255);
				}
			}
			copy.setStops(stops);

			const auto stroke = style::ConvertScaleExact(1.);
			const auto sub = stroke / 2.;
			p.setPen(QPen(QBrush(copy), stroke));

			p.setBrush(*gradient);
			const auto innerf = QRectF(inner);
			if (outline) {
				p.drawPath(
					HistoryView::VideoMessageOutline(*outline, innerf, sub));
			} else {
				p.drawEllipse(innerf.marginsRemoved({ sub, sub, sub, sub }));
			}
			return true;
		});
	};

	raw->paintRequest() | rpl::on_next([=] {
		prepareFrame();

		auto p = QPainter(raw);
		const auto faded = _fadeAnimation.value(_visible ? 1. : 0.);
		if (_fadeAnimation.animating()) {
			p.setOpacity(fadeOpacity());

			const auto center = raw->rect().center();
			p.translate(center);
			const auto scale = kMinScale + (1. - kMinScale) * faded;
			p.scale(scale, scale);
			p.translate(-center);
		} else if (!_visible) {
			return;
		}

		p.drawImage(raw->rect(), _shadow);
		const auto inner = QRect(_extent, _extent, _side, _side);
		const auto weights = shapeWeights();
		const auto outline = _shapeChanges ? &weights : nullptr;
		const auto preview = _fadePreviewAnimation.value(
			_silentPreview ? 1. : 0.);
		const auto frame = _silentPreview
			? lookupPreviewFrame()
			: _cachedPreviewFrame;
		const auto covered = outline
			&& (preview >= 1.)
			&& !frame.image.isNull();
		const auto fading = _fadeContentAnimation.animating();
		if (covered) {
		} else if (!_progressReceived && !fading) {
			paintPlaceholder(p, inner, outline);
		} else {
			if (fading) {
				paintPlaceholder(p, inner, outline);

				const auto to = _progressReceived ? 1. : 0.;
				p.setOpacity(faded * _fadeContentAnimation.value(to));
			}
			if (outline) {
				PaintClippedImage(
					p,
					HistoryView::VideoMessageOutline(weights, inner),
					inner,
					_framePrepared);
			} else {
				p.drawImage(inner, _framePrepared);
			}

			const auto progress = _progressShown.current();
			if (outline) {
				auto hq = PainterHighQualityEnabler(p);
				p.setPen(QPen(
					Qt::white,
					_progressStroke,
					Qt::SolidLine,
					Qt::RoundCap));
				p.setBrush(Qt::NoBrush);
				const auto add = _progressStroke * 3 / 2.;
				p.drawPath(HistoryView::VideoMessageOutline(
					weights,
					inner,
					-add,
					-progress));
			} else {
				const auto full = arc::kFullLength;
				const auto length = int(base::SafeRound(progress * full));
				PaintProgressArc(
					p,
					inner,
					_progressStroke,
					(full / 4) - length,
					length);
			}
		}

		if (preview > 0. && !frame.image.isNull()) {
			p.setOpacity(preview);
			p.drawImage(inner, frame.image);
			if (frame.silent) {
				const auto iconSize = st::historyVideoMessageMuteSize;
				const auto iconRect = style::rtlrect(
					inner.x() + (inner.width() - iconSize) / 2,
					inner.y() + st::msgDateImgDelta,
					iconSize,
					iconSize,
					raw->width());
				p.setPen(Qt::NoPen);
				p.setBrush(st::msgDateImgBg);
				auto hq = PainterHighQualityEnabler(p);
				p.drawEllipse(iconRect);
				st::historyVideoMessageMute.paintInCenter(p, iconRect);
			}
			const auto span = kPreviewProgressSpan;
			const auto from = 3 * arc::kQuarterLength - span / 2;
			p.setOpacity(preview * kPreviewProgressTrackOpacity);
			PaintProgressArc(p, inner, _progressStroke, from, span);
			const auto filled = int(base::SafeRound(frame.progress * span));
			if (filled > 0) {
				p.setOpacity(preview);
				PaintProgressArc(p, inner, _progressStroke, from, filled);
			}
		}
	}, raw->lifetime());

	// Skip some frames, they are sometimes black :(
	_skipFrames = kSkipFrames;
	_descriptor.track->setState(Webrtc::VideoState::Active);

	_descriptor.track->renderNextFrame() | rpl::on_next([=] {
		const auto info = _descriptor.track->frameWithInfo(true);
		if (!info.original.isNull() && _lastAddedIndex != info.index) {
			_lastAddedIndex = info.index;
			if (_skipFrames > 0) {
				--_skipFrames;
			} else {
				_frameOriginal = info.original;
				const auto ts = info.mcstimestamp;
				const auto shape = _shape;
				_private.with([copy = info.original, ts, shape](Private &that) {
					that.push(ts, copy, shape);
				});
			}
		}
		_descriptor.track->markFrameShown();
		raw->update();
	}, raw->lifetime());
	_descriptor.track->markFrameShown();

	fade(true);

	raw->show();
	raw->raise();
}

void RoundVideoRecorder::fade(bool visible) {
	if (_visible == visible) {
		return;
	}
	_visible = visible;
	const auto from = visible ? 0. : 1.;
	const auto to = visible ? 1. : 0.;
	_fadeAnimation.start([=] {
		if (_fadeAnimation.animating() || _visible) {
			_preview->update();
			if (_shapeChooser) {
				_shapeChooser->update();
			}
		} else {
			_preview->hide();
			if (const auto onstack = _descriptor.hidden) {
				onstack(this);
			}
		}
	}, from, to, kFadeDuration);
}

void RoundVideoRecorder::setupShapes() {
	_shapeChooser = std::make_unique<RpWidget>(_descriptor.container);
	const auto chooser = _shapeChooser.get();
	const auto extend = BoxShadow::ExtendFor(st::defaultBoxShadow);
	const auto height = st::historyRecordShapesHeight;
	const auto padding = st::historyRecordShapesPadding;
	const auto locked = bool(_descriptor.lockedShapeChosen);
	const auto names = std::array{
		tr::lng_record_shape_circle(tr::now),
		tr::lng_record_shape_heart(tr::now),
		tr::lng_record_shape_hexagon(tr::now),
		tr::lng_record_shape_squircle(tr::now),
	};
	const auto count = int(names.size());
	chooser->resize(
		extend.left() + 2 * padding + count * height + extend.right(),
		extend.top() + height + extend.bottom());
	for (auto i = 0; i != count; ++i) {
		const auto shape = Data::VideoMessageShape(i);
		const auto cell = CreateChild<AbstractButton>(chooser);
		cell->setGeometry(
			extend.left() + padding + i * height,
			extend.top(),
			height,
			height);
		cell->setAccessibleName(names[i]);
		cell->setClickedCallback([=] {
			chooseShape(shape);
		});
		cell->paintRequest() | rpl::on_next([=] {
			auto p = QPainter(cell);
			p.setOpacity(fadeOpacity());
			PaintShapeChoice(
				p,
				cell->rect(),
				shape,
				(_shape == shape),
				cell->isOver(),
				locked);
		}, cell->lifetime());
	}

	const auto shadow = chooser->lifetime().make_state<BoxShadow>(
		st::defaultBoxShadow);
	chooser->paintRequest() | rpl::on_next([=] {
		auto p = QPainter(chooser);
		p.setOpacity(fadeOpacity());
		const auto pill = chooser->rect().marginsRemoved(extend);
		const auto radius = pill.height() / 2;
		shadow->paint(p, pill, radius);
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		p.setBrush(st::historyToDownBg);
		p.drawRoundedRect(pill, radius, radius);
	}, chooser->lifetime());

	chooser->show();
	chooser->raise();
}

void RoundVideoRecorder::chooseShape(Data::VideoMessageShape shape) {
	if (_paused || _shape == shape) {
		return;
	} else if (_descriptor.lockedShapeChosen
		&& shape != Data::VideoMessageShape::Circle) {
		_descriptor.lockedShapeChosen();
		return;
	} else if (_shapeChanges >= Data::kMaxVideoMessageEvents) {
		return;
	}
	_shapeFrom = shapeWeights();
	_shapeAnimation.stop();
	_shape = shape;
	if (!_shapeChanges) {
		_preparedIndex = -1;
	}
	++_shapeChanges;
	_shapeTo = ScaledShapeWeights(shape, HistoryView::kVideoMessageShapedScale);
	_shapeAnimation.start(
		updater(),
		0.,
		1.,
		kShapeDuration,
		anim::easeOutCirc);
	_shapeChooser->update();
	_preview->update();
}

HistoryView::VideoMessageWeights RoundVideoRecorder::shapeWeights() const {
	const auto progress = _shapeAnimation.value(1.);
	auto result = _shapeFrom;
	for (auto i = 0; i != int(result.size()); ++i) {
		result[i] += (_shapeTo[i] - _shapeFrom[i]) * progress;
	}
	return result;
}

float64 RoundVideoRecorder::fadeOpacity() const {
	const auto faded = _fadeAnimation.value(_visible ? 1. : 0.);
	return faded * faded;
}

auto RoundVideoRecorder::lookupPreviewFrame() const -> PreviewFrame {
	auto sounded = _soundedPreview
		? _soundedPreview->image(_side)
		: QImage();
	const auto silent = (_silentPreview && sounded.isNull());
	const auto progress = sounded.isNull() ? 0. : _previewProgress();
	return {
		.image = silent ? _silentPreview->image(_side) : std::move(sounded),
		.progress = progress,
		.silent = silent,
	};
}

Fn<void()> RoundVideoRecorder::updater() const {
	return [=] {
		_preview->update();
	};
}

void RoundVideoRecorder::pause(Fn<void(RoundVideoResult)> done) {
	if (_paused) {
		return;
	} else if (done) {
		_private.with([done = std::move(done)](Private &that) {
			done(that.finish());
		});
	}
	_paused = true;
	if (_shapeChooser) {
		_shapeChooser->hide();
	}
	prepareFrame(true);
	_progressReceived = false;
	_fadeContentAnimation.start(updater(), 1., 0., kFadeDuration);
	_descriptor.track->setState(Webrtc::VideoState::Inactive);
	if (::Platform::IsMac()) {
		const auto &camera = _descriptor.capturer;
		// Outlive the native disable it queues on macOS.
		camera->withNativeImplementation([camera](void *) {});
	}
	_preview->update();
}

void RoundVideoRecorder::cut(
		RoundVideoPartial partial,
		Fn<void(RoundVideoResult)> done) {
	_private.with([=](Private &) {
		done(CutRoundVideo(partial));
	});
}

void RoundVideoRecorder::showPreview(
		std::shared_ptr<Ui::DynamicImage> silent,
		std::shared_ptr<Ui::DynamicImage> sounded,
		Fn<float64()> progress) {
	_silentPreview = std::move(silent);
	_soundedPreview = std::move(sounded);
	_previewProgress = std::move(progress);
	_silentPreview->subscribeToUpdates(updater());
	_soundedPreview->subscribeToUpdates(updater());
	_fadePreviewAnimation.start(updater(), 0., 1., kFadeDuration);
	_preview->update();
}

void RoundVideoRecorder::resume(RoundVideoPartial partial) {
	if (!_paused) {
		return;
	}
	const auto &retained = partial.video.shapes;
	_shape = retained.empty()
		? Data::VideoMessageShape::Circle
		: retained.back().shape;
	if (_shapeChanges && retained.empty()) {
		_preparedIndex = -1;
	}
	_shapeChanges = int(retained.size());
	_shapeAnimation.stop();
	_shapeFrom = _shapeTo = ScaledShapeWeights(
		_shape,
		retained.empty() ? 1. : HistoryView::kVideoMessageShapedScale);
	_private.with([partial = std::move(partial)](Private &that) mutable {
		that.restart(std::move(partial));
	});
	_paused = false;
	_cachedPreviewFrame = lookupPreviewFrame();
	_previewProgress = nullptr;
	if (const auto preview = base::take(_silentPreview)) {
		preview->subscribeToUpdates(nullptr);
	}
	if (const auto preview = base::take(_soundedPreview)) {
		preview->subscribeToUpdates(nullptr);
	}
	if (!_cachedPreviewFrame.image.isNull()) {
		_fadePreviewAnimation.start(updater(), 1., 0., kFadeDuration);
	}
	// Skip some frames, they are sometimes black :(
	_skipFrames = kSkipFrames;
	// A camera preview may have taken the output.
	_descriptor.capturer->setOutput(_descriptor.track->sink());
	_descriptor.track->setState(Webrtc::VideoState::Active);
	if (_shapeChooser) {
		_shapeChooser->show();
	}
	_preview->update();
}

} // namespace Ui
