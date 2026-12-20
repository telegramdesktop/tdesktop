/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

class DocumentData;
struct RoundData;

namespace Media::Streaming {
class Instance;
struct FrameRequest;
} // namespace Media::Streaming

namespace HistoryView {

using VideoMessageWeights = std::array<float64, 4>;

struct VideoMessageFrameInfo {
	QSize size;
	int64 pts = 0;
	float64 secondsPerTick = 0.;
};

struct VideoMessagePicture {
	QPointF center;
	float64 size = 0.;
	VideoMessageWeights weights = {};
};

struct VideoMessageDrawn {
	VideoMessageWeights outline = {};
	std::array<VideoMessagePicture, 2> pictures;
};

[[nodiscard]] const RoundData *LookupVideoMessageShapes(
	not_null<const DocumentData*> document);
[[nodiscard]] QSize VideoMessageFrameSize(
	const ::Media::Streaming::Instance &instance);
[[nodiscard]] ::Media::Streaming::FrameRequest VideoMessageFrameRequest(
	const RoundData &round,
	QSize frame,
	int side);

[[nodiscard]] QPainterPath VideoMessageOutline(
	const VideoMessageWeights &weights,
	const QRectF &box,
	float64 inset = 0.,
	float64 turns = 1.);
[[nodiscard]] float64 VideoMessageOutlineRadius(
	const VideoMessageWeights &weights,
	const QRectF &box,
	float64 angle);
[[nodiscard]] QPointF VideoMessageOutlinePoint(
	const VideoMessageWeights &weights,
	const QRectF &box,
	float64 inset,
	float64 angle);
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
