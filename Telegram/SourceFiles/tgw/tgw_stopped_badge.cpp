/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "tgw/tgw_stopped_badge.h"

#include "lang/lang_keys.h"
#include "ui/cached_round_corners.h"

#include "styles/style_tgw.h"

namespace Tgw {

void PaintStoppedBadge(
		QPainter &p,
		QRect area,
		const style::TgwStoppedBadge &st,
		style::color bg,
		const Ui::CornersPixmaps &corners,
		style::color fg) {
	const auto &font = st.font;
	const auto padding = st.padding;
	const auto skip = st.skip;
	const auto pillHeight = font->height + 2 * padding.y();
	const auto top = area.y() + (area.height() - pillHeight) / 2;
	const auto left = area.x() + skip;
	const auto right = area.x() + area.width() - skip;
	const auto available = right - left - 2 * padding.x();
	if (available <= 0) {
		return;
	}
	const auto label = font->elided(tr::lng_tgw_stopped(tr::now), available);
	if (label.isEmpty()) {
		return;
	}
	const auto labelWidth = std::min(font->width(label), available);
	const auto pillWidth = labelWidth + 2 * padding.x();
	const auto pill = QRect(
		left + (right - left - pillWidth) / 2,
		top,
		pillWidth,
		pillHeight);
	p.save();
	p.setClipRect(area, Qt::IntersectClip);
	Ui::FillRoundRect(p, pill, bg, corners);
	p.setFont(font);
	p.setPen(fg);
	p.drawText(
		pill.x() + padding.x(),
		pill.y() + padding.y() + font->ascent,
		label);
	p.restore();
}

} // namespace Tgw
