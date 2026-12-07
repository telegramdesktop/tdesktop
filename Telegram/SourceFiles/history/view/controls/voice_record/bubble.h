/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include <QtGui/QColor>

class QPainter;

namespace Ui {
class RpWidgetWrap;
namespace Paint {
class Blobs;
} // namespace Paint
} // namespace Ui

namespace HistoryView::Controls {

inline constexpr auto kRecordMinorSegments = 9;
inline constexpr auto kRecordMajorSegments = 12;

struct RecordBubbleFrame {
	QColor color;
	float outerScale = 0.;
	float radius = 0.;
	float center = 0.;
	float iconRadius = 0.;
};

void PaintRecordBubble(
	QPainter &p,
	Ui::Paint::Blobs &blobs,
	const RecordBubbleFrame &frame,
	bool gpu);
[[nodiscard]] bool CanShowRecordBubbleOverlay(QWidget *button);
[[nodiscard]] std::unique_ptr<Ui::RpWidgetWrap> CreateRecordBubbleOverlay(
	QWidget *button,
	const Ui::Paint::Blobs &blobs,
	Fn<RecordBubbleFrame()> frame,
	Fn<void()> failed);

} // namespace HistoryView::Controls
