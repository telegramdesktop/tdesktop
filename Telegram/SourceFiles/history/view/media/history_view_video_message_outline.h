/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "data/data_document_shapes.h"

namespace HistoryView {

using VideoMessageWeights = std::array<float64, 4>;

inline constexpr auto kVideoMessageShapedScale = 1.075;

[[nodiscard]] VideoMessageWeights VideoMessageShapeWeights(
	Data::VideoMessageShape shape);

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

} // namespace HistoryView
