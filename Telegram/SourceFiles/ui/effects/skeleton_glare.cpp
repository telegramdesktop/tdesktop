/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "ui/effects/skeleton_glare.h"

#include "ui/rp_widget.h"

namespace Ui::Skeleton {
namespace {

constexpr auto kWait = crl::time(1000);
constexpr auto kSlide = crl::time(1000);

} // namespace

QLinearGradient Gradient(
		float64 start,
		int width,
		const QColor &base,
		const QColor &center) {
	auto result = QLinearGradient(start, 0, start + width, 0);
	result.setStops({ { 0., base }, { .5, center }, { 1., base } });
	return result;
}

Glare::Glare(not_null<RpWidget*> widget, QColor background) {
	widget->widthValue() | rpl::on_next([=](int width) {
		_effect.width = width;
		const auto update = [=] { widget->update(); };
		_effect.validate(background, update, kWait, kSlide);
	}, _lifetime);
}

void Glare::paint(QPainter &p, QSize size) const {
	if (_effect.glare.birthTime) {
		const auto width = _effect.width;
		const auto x = -width
			+ (size.width() + 2 * width) * _effect.progress(crl::now());
		p.drawTiledPixmap(x, 0, width, size.height(), _effect.pixmap, 0, 0);
	}
}

} // namespace Ui::Skeleton
