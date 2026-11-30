/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "calls/broadcast/calls_broadcast_listener_video.h"

#include "base/concurrent_timer.h"
#include "calls/broadcast/calls_broadcast_listener_player.h"
#include "calls/broadcast/calls_broadcast_part_media.h"
#include "calls/broadcast/calls_broadcast_unified_part.h"
#include "ffmpeg/ffmpeg_utility.h"
#include "media/streaming/media_streaming_utility.h"

#include <macos/Sources/BroadcastAudio/BroadcastAudioCore.h>

#include <cstring>

namespace Calls::Broadcast {
namespace {

using Media::Streaming::Stream;
using Media::Streaming::kMaxFrameArea;

constexpr auto kTick = crl::time(16);

[[nodiscard]] bool SameRatio(AVRational a, AVRational b) {
	return (a.num == b.num) && (a.den == b.den);
}

[[nodiscard]] bool SameExtradata(
		not_null<const AVCodecParameters*> a,
		not_null<const AVCodecParameters*> b) {
	const auto size = a->extradata_size;
	return (size == b->extradata_size)
		&& (size <= 0 || !memcmp(a->extradata, b->extradata, size));
}

[[nodiscard]] bool SameVideo(const Stream &was, const Stream &now) {
	const auto a = was.parameters.get();
	const auto b = now.parameters.get();
	return a
		&& b
		&& (a->codec_id == b->codec_id)
		&& SameExtradata(a, b)
		&& (a->format == b->format)
		&& (a->profile == b->profile)
		&& (a->level == b->level)
		&& (a->width == b->width)
		&& (a->height == b->height)
		&& SameRatio(a->sample_aspect_ratio, b->sample_aspect_ratio)
		&& (a->field_order == b->field_order)
		&& (a->color_range == b->color_range)
		&& (a->color_primaries == b->color_primaries)
		&& (a->color_trc == b->color_trc)
		&& (a->color_space == b->color_space)
		&& (a->chroma_location == b->chroma_location)
		&& SameRatio(was.timeBase, now.timeBase);
}

[[nodiscard]] std::optional<Stream> OpenVideo(
		const QByteArray &bytes,
		const std::string &endpoint) {
	const auto header = ParseUnifiedHeader(bytes);
	if (!header || header->endpoint != endpoint) {
		return std::nullopt;
	}
	auto demuxed = Demux(bytes, *header);
	if (!demuxed
		|| !demuxed->video.parameters
		|| demuxed->video.queue.empty()) {
		return std::nullopt;
	}
	return std::move(demuxed->video);
}

[[nodiscard]] FFmpeg::CodecPointer MakeVideoCodec(
		const Stream &stream,
		bool hwAllowed) {
	return FFmpeg::MakeCodecPointer({
		.parameters = stream.parameters.get(),
		.timeBase = stream.timeBase,
		.hwAllowed = hwAllowed,
		.videoMaxArea = kMaxFrameArea,
	});
}

} // namespace

class ListenerVideo::Playhead final {
public:
	struct Play {
		int64 timestamp = 0;
		crl::time hostTime = 0;
		crl::time offset = 0;
	};

	void add(Play play);
	[[nodiscard]] std::optional<Play> effective(crl::time now);
	void clear();

private:
	QMutex _mutex;
	std::vector<Play> _plays;

};

class ListenerVideo::Decoder final {
public:
	Decoder(
		crl::weak_on_queue<Decoder> weak,
		std::string endpoint,
		std::weak_ptr<Webrtc::SinkInterface> sink,
		std::shared_ptr<Playhead> playhead,
		std::weak_ptr<ListenerAudio> audio,
		bool hwAllowed);

	void setSink(std::weak_ptr<Webrtc::SinkInterface> sink);
	void add(int64 timestamp, QByteArray &&bytes);
	void tick();
	void interrupt();

private:
	struct Frame {
		FFmpeg::FramePointer frame;
		float64 time = 0.;
		int index = 0;
	};
	struct Slot {
		Stream video;
		std::deque<Frame> frames;
		std::optional<float64> origin;
		float64 time = 0.;
		int decoded = 0;
		int shown = -1;
		bool finished = false;
	};

	void activate(int64 timestamp);
	void setup(Stream &video);
	[[nodiscard]] const Frame *frameAt(Slot &slot, float64 time);
	[[nodiscard]] bool readFrame(Slot &slot);
	[[nodiscard]] FFmpeg::FramePointer transfer(
		not_null<AVFrame*> decoded);
	void finish(Slot &slot);
	void present(const Slot &slot, const Frame &frame, int64 timestamp);
	[[nodiscard]] bool playing(int64 timestamp) const;

	const std::string _endpoint;
	const std::shared_ptr<Playhead> _playhead;
	const std::weak_ptr<ListenerAudio> _audio;
	std::weak_ptr<Webrtc::SinkInterface> _sink;
	base::flat_map<int64, Slot> _slots;
	std::optional<int64> _active;
	Stream _stream;
	FrameConverter _converter;
	bool _hwAllowed = false;
	base::ConcurrentTimer _timer;

};

void ListenerVideo::Playhead::add(Play play) {
	QMutexLocker lock(&_mutex);
	_plays.push_back(play);
}

auto ListenerVideo::Playhead::effective(crl::time now)
-> std::optional<Play> {
	QMutexLocker lock(&_mutex);
	auto selected = (const Play*)nullptr;
	for (const auto &play : _plays) {
		if (play.hostTime <= now
			&& (!selected
				|| play.hostTime >= selected->hostTime)) {
			selected = &play;
		}
	}
	if (!selected) {
		return std::nullopt;
	}
	const auto result = *selected;
	std::erase_if(_plays, [&](const Play &play) {
		return (play.hostTime < result.hostTime);
	});
	return result;
}

void ListenerVideo::Playhead::clear() {
	QMutexLocker lock(&_mutex);
	_plays.clear();
}

ListenerVideo::Decoder::Decoder(
	crl::weak_on_queue<Decoder> weak,
	std::string endpoint,
	std::weak_ptr<Webrtc::SinkInterface> sink,
	std::shared_ptr<Playhead> playhead,
	std::weak_ptr<ListenerAudio> audio,
	bool hwAllowed)
: _endpoint(std::move(endpoint))
, _playhead(std::move(playhead))
, _audio(std::move(audio))
, _sink(std::move(sink))
, _hwAllowed(hwAllowed)
, _timer(std::move(weak), [=] { tick(); }) {
}

void ListenerVideo::Decoder::setSink(
		std::weak_ptr<Webrtc::SinkInterface> sink) {
	_sink = std::move(sink);
}

void ListenerVideo::Decoder::add(int64 timestamp, QByteArray &&bytes) {
	if (_active == timestamp) {
		_active = std::nullopt;
		_stream.queue.clear();
	}
	_slots.remove(timestamp);
	if (auto video = OpenVideo(bytes, _endpoint)) {
		_slots.emplace(timestamp, Slot{ .video = std::move(*video) });
	} else if (!bytes.isEmpty()) {
		LOG(("Voice Chat Stream Error: Bad video part %1."
			).arg(timestamp));
	}
	tick();
}

void ListenerVideo::Decoder::tick() {
	const auto now = crl::now();
	const auto play = _playhead->effective(now);
	if (!play) {
		return;
	}
	const auto timestamp = play->timestamp;
	_slots.erase(begin(_slots), _slots.lower_bound(timestamp));
	if (_active != timestamp) {
		activate(timestamp);
	}
	const auto i = _slots.find(timestamp);
	if (i != end(_slots)) {
		auto &slot = i->second;
		const auto time = (now - play->hostTime + play->offset)
			/ 1000.;
		const auto frame = frameAt(slot, time);
		if (frame && frame->index != slot.shown) {
			slot.shown = frame->index;
			present(slot, *frame, timestamp);
		}
		if (slot.finished && slot.frames.size() < 2) {
			_slots.erase(i);
		}
	}
	if (!_slots.empty()) {
		_timer.callOnce(kTick);
	}
}

void ListenerVideo::Decoder::interrupt() {
	_timer.cancel();
	_sink.reset();
}

void ListenerVideo::Decoder::activate(int64 timestamp) {
	_active = timestamp;
	_stream.queue.clear();
	const auto i = _slots.find(timestamp);
	if (i == end(_slots)) {
		return;
	}
	auto &slot = i->second;
	if (_stream.codec && SameVideo(_stream, slot.video)) {
		avcodec_flush_buffers(_stream.codec.get());
	} else {
		setup(slot.video);
	}
	if (!_stream.codec) {
		finish(slot);
		return;
	}
	_stream.queue = std::move(slot.video.queue);
	_stream.invalidDataPackets = 0;
}

void ListenerVideo::Decoder::setup(Stream &video) {
	const auto id = video.parameters->codec_id;
	const auto hw = _hwAllowed
		&& (id == AV_CODEC_ID_H264 || id == AV_CODEC_ID_HEVC);
	_stream.codec = nullptr;
	_stream.parameters = std::move(video.parameters);
	_stream.timeBase = video.timeBase;
	_stream.codec = MakeVideoCodec(_stream, hw);
	if (!_stream.codec && hw) {
		_stream.codec = MakeVideoCodec(_stream, false);
	}
	_stream.softwareFallback = _stream.codec
		&& (_stream.codec->codec
			!= FFmpeg::FindDecoder(_stream.codec.get()));
}

auto ListenerVideo::Decoder::frameAt(Slot &slot, float64 time)
-> const Frame* {
	auto &frames = slot.frames;
	while (true) {
		while (frames.size() >= 2 && time >= frames[1].time) {
			frames.pop_front();
		}
		if (frames.size() >= 2 || !readFrame(slot)) {
			break;
		}
	}
	return frames.empty() ? nullptr : &frames.front();
}

bool ListenerVideo::Decoder::readFrame(Slot &slot) {
	if (slot.finished) {
		return false;
	} else if (!_stream.decodedFrame) {
		_stream.decodedFrame = FFmpeg::MakeFramePointer();
	}
	const auto error = _stream.decodedFrame
		? Media::Streaming::ReadNextFrame(_stream)
		: FFmpeg::AvErrorWrap(AVERROR(ENOMEM));
	if (error) {
		if (error.code() != AVERROR_EOF) {
			FFmpeg::LogError(u"avcodec_receive_frame"_q, error);
		}
		finish(slot);
		return false;
	}
	const auto decoded = _stream.decodedFrame.get();
	if (!ValidVideoFrame(slot.video, decoded)) {
		LOG(("Voice Chat Stream Error: Bad video frame %1x%2."
			).arg(decoded->width).arg(decoded->height));
		finish(slot);
		return false;
	}
	const auto pts = (decoded->pts != AV_NOPTS_VALUE)
		? decoded->pts
		: decoded->best_effort_timestamp;
	if (pts != AV_NOPTS_VALUE) {
		const auto seconds = pts * av_q2d(_stream.timeBase);
		if (!slot.origin) {
			slot.origin = seconds;
		}
		slot.time = seconds - *slot.origin;
	}
	auto frame = decoded->hw_frames_ctx
		? transfer(decoded)
		: base::take(_stream.decodedFrame);
	if (!frame) {
		_hwAllowed = false;
		_stream.codec = nullptr;
		finish(slot);
		return false;
	}
	slot.frames.push_back({
		.frame = std::move(frame),
		.time = slot.time,
		.index = slot.decoded++,
	});
	return true;
}

FFmpeg::FramePointer ListenerVideo::Decoder::transfer(
		not_null<AVFrame*> decoded) {
	const auto aspect = decoded->sample_aspect_ratio;
	auto result = FFmpeg::MakeFramePointer();
	if (!result
		|| !Media::Streaming::TransferFrame(
			_stream,
			decoded,
			result.get())) {
		LOG(("Voice Chat Stream Error: "
			"Failed accelerated decoding from format %1."
			).arg(int(decoded->format)));
		return nullptr;
	}
	result->sample_aspect_ratio = aspect;
	return result;
}

void ListenerVideo::Decoder::finish(Slot &slot) {
	slot.finished = true;
	_stream.queue.clear();
}

void ListenerVideo::Decoder::present(
		const Slot &slot,
		const Frame &frame,
		int64 timestamp) {
	const auto sink = _sink.lock();
	if (!sink) {
		return;
	}
	const auto prepared = _converter.prepare(
		slot.video,
		frame.frame.get());
	if (prepared && playing(timestamp)) {
		Webrtc::PushFrame(sink, prepared, slot.video.rotation);
	}
}

bool ListenerVideo::Decoder::playing(int64 timestamp) const {
	const auto audio = _audio.lock();
	const auto core = audio ? audio->core() : nullptr;
	if (!core || !core->isActive()) {
		return false;
	}
	const auto play = _playhead->effective(crl::now());
	return play && (play->timestamp == timestamp);
}

ListenerVideo::ListenerVideo(
	std::weak_ptr<ListenerAudio> audio,
	bool hwAllowed)
: _audio(std::move(audio))
, _playhead(std::make_shared<Playhead>())
, _hwAllowed(hwAllowed) {
}

ListenerVideo::~ListenerVideo() {
	_playhead->clear();
	for (auto &[_, endpoint] : _endpoints) {
		retire(endpoint);
	}
}

void ListenerVideo::setSinks(SinkMap sinks) {
	for (auto i = begin(_endpoints); i != end(_endpoints);) {
		if (sinks.contains(i->first)) {
			++i;
		} else {
			retire(i->second);
			i = _endpoints.erase(i);
		}
	}
	for (auto &[id, sink] : sinks) {
		auto &endpoint = _endpoints[id];
		if (endpoint.decoder) {
			endpoint.decoder->with([sink](Decoder &decoder) {
				decoder.setSink(sink);
			});
		}
		endpoint.sink = std::move(sink);
	}
}

void ListenerVideo::deliver(LoadedPart &&part) {
	const auto i = _endpoints.find(part.endpoint);
	if (i == end(_endpoints)) {
		return;
	}
	auto &endpoint = i->second;
	const auto timestamp = part.request.timestamp;
	const auto media = !part.bytes.isEmpty();
	if (!endpoint.decoder) {
		if (!media || endpoint.sink.expired()) {
			return;
		}
		endpoint.decoder = std::make_unique<
			crl::object_on_queue<Decoder>>(
			i->first,
			base::duplicate(endpoint.sink),
			_playhead,
			_audio,
			_hwAllowed);
	}
	if (media) {
		endpoint.newest = std::max(endpoint.newest, timestamp);
	}
	endpoint.decoder->with([
		timestamp,
		bytes = std::move(part.bytes)
	](Decoder &decoder) mutable {
		decoder.add(timestamp, std::move(bytes));
	});
}

void ListenerVideo::play(
		int64 timestamp,
		crl::time hostTime,
		crl::time offset) {
	_playhead->add({
		.timestamp = timestamp,
		.hostTime = hostTime,
		.offset = offset,
	});
	const auto effective = _playhead->effective(crl::now());
	for (auto &[_, endpoint] : _endpoints) {
		if (!endpoint.decoder) {
			continue;
		} else if (effective
			&& endpoint.newest < effective->timestamp) {
			retire(endpoint);
		} else {
			endpoint.decoder->with([](Decoder &decoder) {
				decoder.tick();
			});
		}
	}
}

void ListenerVideo::retire(Endpoint &endpoint) {
	if (const auto owner = base::take(endpoint.decoder)) {
		owner->with([](Decoder &decoder) { decoder.interrupt(); });
	}
}

} // namespace Calls::Broadcast
