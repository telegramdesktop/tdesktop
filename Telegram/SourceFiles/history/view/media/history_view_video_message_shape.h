/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "history/view/media/history_view_video_message_outline.h"

class DocumentData;
struct RoundData;

namespace Media::Streaming {
class Instance;
struct FrameRequest;
} // namespace Media::Streaming

namespace HistoryView {

struct VideoMessageFrameInfo {
	QSize size;
	int64 pts = 0;
	float64 secondsPerTick = 0.;
};

struct VideoMessagePicture {
	QPointF center;
	float64 size = 0.;
	VideoMessageWeights weights = {};

	friend inline bool operator==(
		const VideoMessagePicture &,
		const VideoMessagePicture &) = default;
};

struct VideoMessageDrawn {
	std::array<VideoMessagePicture, 2> pictures;

	[[nodiscard]] const VideoMessageWeights *singleOutline() const;

	friend inline bool operator==(
		const VideoMessageDrawn &,
		const VideoMessageDrawn &) = default;
};

[[nodiscard]] const RoundData *LookupVideoMessageShapes(
	not_null<const DocumentData*> document);
[[nodiscard]] QSize VideoMessageFrameSize(
	const ::Media::Streaming::Instance &instance);
[[nodiscard]] ::Media::Streaming::FrameRequest VideoMessageFrameRequest(
	const RoundData &round,
	QSize frame,
	int side);

[[nodiscard]] QRectF VideoMessagePictureBox(
	const VideoMessagePicture &picture,
	const QRectF &box);
[[nodiscard]] QPainterPath VideoMessageDrawnPath(
	const VideoMessageDrawn &drawn,
	const QRectF &box,
	float64 extend = 0.);

VideoMessageDrawn PaintVideoMessageFrame(
	QPainter &p,
	QRect box,
	const RoundData &round,
	const QImage &image,
	const VideoMessageFrameInfo &frame);

} // namespace HistoryView
