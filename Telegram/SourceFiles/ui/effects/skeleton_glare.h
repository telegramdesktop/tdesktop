/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "ui/effects/animations.h"
#include "ui/effects/glare.h"

namespace Ui {
class RpWidget;
} // namespace Ui

namespace Ui::Skeleton {

[[nodiscard]] QLinearGradient Gradient(
		float64 start,
		int width,
		const QColor &base,
		const QColor &center);
[[nodiscard]] QBrush ShimmerBrush(int width, QColor color, bool animating);

class Glare final {
public:
	Glare() = default;
	Glare(not_null<RpWidget*> widget, QColor background);

	void validate(not_null<RpWidget*> widget, int width, QColor background);
	void stop();
	void paint(QPainter &p, QSize size) const;
	void paintRounded(QPainter &p, QRectF rect, int radius) const;

private:
	GlareEffect _effect;
	rpl::lifetime _lifetime;

};

} // namespace Ui::Skeleton
