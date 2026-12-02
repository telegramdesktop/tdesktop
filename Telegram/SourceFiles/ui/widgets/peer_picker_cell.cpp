/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "ui/widgets/peer_picker_cell.h"

#include "ui/painter.h"
#include "ui/rect.h"

#include "styles/style_layers.h"
#include "styles/style_peer_picker_cell.h"

#include <QtGui/QTextLayout>

namespace Ui {

void PaintPickerTile(
		QPainter &p,
		const style::PeerPickerCell &st,
		QRect cell,
		const QString &text,
		bool active,
		Fn<void(QRect)> paintIcon) {
	const auto &item = st.item;
	const auto size = 2 * item.checkbox.imageRadius;
	const auto left = rect::center(cell).x() - size / 2;
	paintIcon(QRect(left, cell.y() + st.photoTop, size, size));
	p.setPen(active ? item.nameFgChecked : item.nameFg);
	p.setFont(item.nameStyle.font);
	const auto label = cell.adjusted(
		st.columnSkip / 2,
		st.photoTop + size + st.nameTop,
		-st.columnSkip / 2,
		0);
	const auto metrics = p.fontMetrics();
	auto layout = QTextLayout(text, p.font());
	layout.beginLayout();
	auto line = layout.createLine();
	if (line.isValid()) {
		line.setLineWidth(label.width());
		const auto split = line.textLength();
		p.drawText(
			label,
			style::al_top,
			metrics.elidedText(
				text.left(split).trimmed(),
				Qt::ElideRight,
				label.width()));
		p.drawText(
			label.translated(0, metrics.height()),
			style::al_top,
			metrics.elidedText(
				text.mid(split).trimmed(),
				Qt::ElideRight,
				label.width()));
	}
	layout.endLayout();
}

} // namespace Ui
