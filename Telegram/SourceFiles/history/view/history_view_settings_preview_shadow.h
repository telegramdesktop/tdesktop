/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "ui/rp_widget.h"

#include <QtGui/QPixmap>

namespace HistoryView {

class SettingsPreviewShadow final : public Ui::RpWidget {
public:
	struct Frame {
		QRect inner;
		QPoint tip;
		int arrow = 0;
		float64 radius = 0.;
		float64 progress = 1.;

		[[nodiscard]] float64 phase(float64 start, float64 end) const;
		void transform(QPainter &p) const;
		QPainterPath paint(QPainter &p, float64 rounding) const;
		void paintSnapshot(
			QPainter &p,
			const QPixmap &snapshot,
			QPoint position) const;
	};

	SettingsPreviewShadow(
		not_null<Ui::RpWidget*> owner,
		Fn<Frame()> frame);

protected:
	void paintEvent(QPaintEvent *event) override;

private:
	Fn<Frame()> _frame;
	QPixmap _mask;
	QRect _inner;
	QPoint _tip;
	QColor _color;
	int _maskRadius = -1;

};

} // namespace HistoryView
