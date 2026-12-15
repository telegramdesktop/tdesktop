/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "ui/effects/animations.h"

namespace Ui {

class RpWidget;

class GiftsGridSkeleton final {
public:
	explicit GiftsGridSkeleton(not_null<RpWidget*> grid);

	void setRects(std::vector<QRect> &&rects);

private:
	void paint(QRect clip);

	const not_null<RpWidget*> _grid;
	std::vector<QRect> _rects;
	Animations::Basic _shimmer;
	rpl::lifetime _lifetime;

};

void ToggleGiftsGridSkeleton(
	std::unique_ptr<GiftsGridSkeleton> &skeleton,
	not_null<RpWidget*> grid,
	bool shown);

} // namespace Ui
