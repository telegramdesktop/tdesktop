/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/controls/voice_record/bubble.h"
#include "ui/paint/blobs.h"

#include <QtGui/QPainter>

namespace HistoryView::Controls {

void PaintRecordBubble(
		QPainter &p,
		Ui::Paint::Blobs &blobs,
		const RecordBubbleFrame &frame,
		bool gpu) {
	const auto brush = QBrush(frame.color);
	if (!gpu) {
		blobs.paint(p, brush, frame.outerScale);
	}
	const auto radius = gpu ? frame.iconRadius : frame.radius;
	p.setPen(Qt::NoPen);
	p.setBrush(brush);
	p.drawEllipse(QPointF(), radius, radius);
}

} // namespace HistoryView::Controls
