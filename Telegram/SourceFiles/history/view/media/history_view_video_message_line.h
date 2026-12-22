/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include <QtGui/QPainterPath>

namespace HistoryView {

struct VideoMessageDrawn;

struct VideoMessageJointCut {
	QPainterPath path;
	std::optional<QPointF> end;
};

[[nodiscard]] QPainterPath VideoMessageJointLine(
	const VideoMessageDrawn &drawn,
	const QRectF &box,
	float64 inset);
[[nodiscard]] VideoMessageJointCut VideoMessageJointProgress(
	const QPainterPath &line,
	QPointF center,
	float64 progress,
	bool reversed = false);
[[nodiscard]] float64 VideoMessageJointDragged(
	const QPainterPath &line,
	QPointF center,
	QPointF offset,
	float64 progress,
	float64 reach);

} // namespace HistoryView
