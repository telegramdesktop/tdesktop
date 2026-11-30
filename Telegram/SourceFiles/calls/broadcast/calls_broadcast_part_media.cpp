/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "calls/broadcast/calls_broadcast_part_media.h"

#include "calls/broadcast/calls_broadcast_unified_part.h"
#include "ffmpeg/ffmpeg_bytes_io_wrap.h"
#include "media/media_common.h"

namespace Calls::Broadcast {
namespace {

using Media::Streaming::Stream;
using Media::Streaming::kMaxFrameArea;

constexpr auto kMaxPartPackets = 1024;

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

} // namespace

std::optional<Demuxed> Demux(
		const QByteArray &bytes,
		const UnifiedHeader &header) {
	auto wrap = FFmpeg::ReadBytesWrap{
		.size = bytes.size() - header.sliceOffset,
		.data = reinterpret_cast<const uchar*>(bytes.constData())
			+ header.sliceOffset,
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
	result.video.rotation = header.rotation;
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

bool ValidVideoFrame(const Stream &video, not_null<const AVFrame*> frame) {
	const auto coded = QSize(frame->width, frame->height);
	const auto display = DisplaySize(video, frame);
	return Media::ValidFrameSize(coded, kMaxFrameArea)
		&& Media::ValidFrameSize(display, kMaxFrameArea);
}

const AVFrame *FrameConverter::prepare(
		const Stream &video,
		not_null<const AVFrame*> frame) {
	const auto size = QSize(frame->width, frame->height);
	const auto display = DisplaySize(video, frame);
	if (frame->format == AV_PIX_FMT_YUV420P && display == size) {
		return frame.get();
	}
	_swscale = FFmpeg::MakeSwscalePointer(
		size,
		frame->format,
		display,
		AV_PIX_FMT_YUV420P,
		&_swscale);
	if (!_swscale) {
		return nullptr;
	} else if (!_converted
		|| _converted->width != display.width()
		|| _converted->height != display.height()) {
		_converted = MakeI420Frame(display);
		if (!_converted) {
			return nullptr;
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
	return (scaled > 0) ? _converted.get() : nullptr;
}

} // namespace Calls::Broadcast
