/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "settings/settings_sidebar.h"

#include "ui/painter.h"
#include "ui/rp_widget.h"

#include "styles/style_settings.h"

namespace Settings {

void PaintSidebarCard(not_null<Ui::RpWidget*> wrap) {
	wrap->paintOn([=](QPainter &p) {
		const auto x = st::settingsSidebarInset;
		const auto radius = st::settingsSidebarRadius;
		const auto hq = PainterHighQualityEnabler(p);
		const auto rect = wrap->rect().adjusted(x, 0, -x, 0);
		const auto border = st::lineWidth;
		p.setPen(Qt::NoPen);
		p.setBrush(st::shadowFg);
		p.drawRoundedRect(rect, radius, radius);
		p.setBrush(st::boxBg);
		p.drawRoundedRect(
			rect.adjusted(border, border, -border, -border),
			radius - border,
			radius - border);
	});
}

} // namespace Settings
