/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "media/streaming/media_streaming_utility.h"

namespace Calls::Broadcast {

struct UnifiedHeader;

struct Demuxed {
	Media::Streaming::Stream audio;
	Media::Streaming::Stream video;
};

[[nodiscard]] std::optional<Demuxed> Demux(
	const QByteArray &bytes,
	const UnifiedHeader &header);

[[nodiscard]] bool ValidVideoFrame(
	const Media::Streaming::Stream &video,
	not_null<const AVFrame*> frame);

class FrameConverter final {
public:
	[[nodiscard]] const AVFrame *prepare(
		const Media::Streaming::Stream &video,
		not_null<const AVFrame*> frame);

private:
	FFmpeg::SwscalePointer _swscale;
	FFmpeg::FramePointer _converted;

};

} // namespace Calls::Broadcast
