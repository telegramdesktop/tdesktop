/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "boxes/star_gift_grid_skeleton.h"

#include "ui/effects/skeleton_glare.h"
#include "ui/painter.h"
#include "ui/rp_widget.h"

#include "styles/style_credits.h"

namespace Ui {

GiftsGridSkeleton::GiftsGridSkeleton(not_null<RpWidget*> grid)
: _grid(grid)
, _shimmer([=] { grid->update(); }) {
	grid->paintRequest() | rpl::on_next([=](QRect clip) {
		paint(clip);
	}, _lifetime);

	if (!anim::Disabled()) {
		_shimmer.start();
	}
}

void GiftsGridSkeleton::setRects(std::vector<QRect> &&rects) {
	_rects = std::move(rects);
	_grid->update();
}

void GiftsGridSkeleton::paint(QRect clip) {
	auto p = QPainter(_grid);
	auto hq = PainterHighQualityEnabler(p);
	p.setPen(Qt::NoPen);
	p.setBrush(Skeleton::ShimmerBrush(
		_grid->width(),
		st::windowSubTextFg->c,
		_shimmer.animating()));
	const auto radius = st::giftBoxGiftRadius;
	for (const auto &rect : _rects) {
		if (rect.intersects(clip)) {
			p.drawRoundedRect(rect, radius, radius);
		}
	}
}

void ToggleGiftsGridSkeleton(
		std::unique_ptr<GiftsGridSkeleton> &skeleton,
		not_null<RpWidget*> grid,
		bool shown) {
	if (!shown) {
		if (base::take(skeleton)) {
			grid->update();
		}
	} else if (!skeleton) {
		skeleton = std::make_unique<GiftsGridSkeleton>(grid);
	}
}

} // namespace Ui
