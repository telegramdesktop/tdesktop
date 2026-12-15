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
constexpr auto kShimmerDuration = crl::time(1400);

template <typename Rect>
void PaintGlare(
		QPainter &p,
		const GlareEffect &effect,
		Rect rect,
		int radius) {
	if (!effect.glare.birthTime) {
		return;
	}
	const auto progress = effect.progress(crl::now());
	if (progress < 0. || progress > 1.) {
		return;
	}
	const auto width = effect.width;
	const auto x = rect.x() - width + (rect.width() + 2 * width) * progress;
	const auto target = Rect(x, rect.y(), width, rect.height());
	if (radius) {
		auto clip = QPainterPath();
		clip.addRoundedRect(rect, radius, radius);
		p.save();
		p.setClipPath(clip);
	}
	p.drawTiledPixmap(target, effect.pixmap);
	if (radius) {
		p.restore();
	}
}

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

QBrush ShimmerBrush(int width, QColor color, bool animating) {
	color.setAlphaF(.19);
	if (!animating) {
		return color;
	}
	auto light = color;
	light.setAlphaF(.09);
	const auto phase = (crl::now() % kShimmerDuration)
		/ float64(kShimmerDuration);
	const auto start = width * (2 * phase - 1);
	return Gradient(start, width, color, light);
}

Glare::Glare(not_null<RpWidget*> widget, QColor background) {
	widget->widthValue() | rpl::on_next([=](int width) {
		validate(widget, width, background);
	}, _lifetime);
}

void Glare::validate(
		not_null<RpWidget*> widget,
		int width,
		QColor background) {
	_effect.width = width;
	const auto update = [=] { widget->update(); };
	_effect.validate(background, update, kWait, kSlide);
}

void Glare::stop() {
	_effect.animation.stop();
}

void Glare::paint(QPainter &p, QSize size) const {
	PaintGlare(p, _effect, QRect(QPoint(), size), 0);
}

void Glare::paintRounded(QPainter &p, QRectF rect, int radius) const {
	PaintGlare(p, _effect, rect, radius);
}

} // namespace Ui::Skeleton
