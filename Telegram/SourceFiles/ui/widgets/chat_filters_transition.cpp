/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "ui/widgets/chat_filters_transition.h"

#include "ui/widgets/scroll_area.h"
#include "ui/rect.h"
#include "ui/ui_utility.h"

#include <QtGui/QPainter>

namespace Ui {
namespace {

constexpr auto kDuration = crl::time(230);

} // namespace

ChatFiltersTransition::ChatFiltersTransition(
	not_null<ScrollArea*> scroll,
	style::color background)
: RpWidget(scroll)
, _scroll(scroll)
, _background(background) {
	setAttribute(Qt::WA_TransparentForMouseEvents);
	hide();
	scroll->sizeValue() | rpl::on_next([=] { stop(); }, lifetime());
	style::PaletteChanged() | rpl::on_next([=] { stop(); }, lifetime());
}

ChatFiltersTransition::Frames ChatFiltersTransition::capture(
		const Layout &layout) const {
	auto result = Frames();
	const auto widget = _scroll->widget();
	const auto image = GrabWidgetToImage(widget);
	const auto ratio = image.devicePixelRatio();
	for (const auto &[id, rect, anchor] : layout) {
		if (!rect.isEmpty()) {
			const auto pixels = QRect(
				rect.topLeft() * ratio,
				rect.size() * ratio);
			result.push_back({
				id,
				rect::center(rect),
				image.copy(pixels),
				anchor,
			});
		}
	}
	return result;
}

void ChatFiltersTransition::begin(const Layout &layout) {
	if (anim::Disabled() || !_scroll->isVisible() || layout.empty()) {
		stop();
		return;
	}
	_origin = _scroll->widget()->pos();
	_from = _animation.animating()
		? current(_animation.value(1.))
		: capture(layout);
	_animation.stop();
	_motions.clear();
	hide();
}

void ChatFiltersTransition::finish(const Layout &layout) {
	if (_from.empty() || layout.empty() || !_scroll->isVisible()) {
		stop();
		return;
	}
	const auto target = capture(layout);
	for (auto &was : _from) {
		was.center += _origin - _scroll->widget()->pos();
		if (ranges::find(target, was.id, &Frame::id) == end(target)) {
			auto &motion = _motions.emplace_back(Motion{ was, was });
			motion.to.opacity = 0.;
		}
	}
	auto changed = !_motions.empty();
	for (const auto &now : target) {
		const auto i = ranges::find(_from, now.id, &Frame::id);
		if (i == end(_from)) {
			auto &motion = _motions.emplace_back(Motion{ now, now });
			motion.from.opacity = 0.;
			changed = true;
		} else {
			const auto blend = (i->image != now.image);
			_motions.push_back({ *i, now, blend });
			changed |= blend || i->center != now.center || i->opacity != 1.;
		}
	}
	_from.clear();
	if (!changed) {
		stop();
		return;
	}
	const auto distance = [](const Motion &motion) {
		return (motion.to.center - motion.from.center).manhattanLength();
	};
	ranges::stable_sort(_motions, ranges::less(), distance);
	setGeometry(_scroll->viewport()->geometry());
	raise();
	show();
	const auto tick = [=](float64 progress) {
		if (progress == 1.) {
			stop();
		} else {
			update();
		}
	};
	_animation.start(tick, 0., 1., kDuration, anim::sineInOut);
}

void ChatFiltersTransition::stop() {
	_animation.stop();
	hide();
	_from.clear();
	_motions.clear();
}

QRect ChatFiltersTransition::Frame::bounds() const {
	const auto rect = QRect(QPoint(), image.deviceIndependentSize().toSize());
	return rect.translated(-rect::center(rect) - anchor);
}

QPoint ChatFiltersTransition::Motion::anchor(float64 progress) const {
	return from.anchor + (to.anchor - from.anchor) * progress;
}

QPoint ChatFiltersTransition::Motion::center(float64 progress) const {
	return from.center + (to.center - from.center) * progress;
}

float64 ChatFiltersTransition::Motion::opacity(float64 progress) const {
	if (!to.opacity) {
		return from.opacity * std::max(0., 1. - 2. * progress);
	} else if (!from.opacity) {
		return to.opacity * std::max(0., 2. * progress - 1.);
	}
	return from.opacity + (to.opacity - from.opacity) * progress;
}

void ChatFiltersTransition::Motion::paint(
		QPainter &p,
		QPoint position,
		float64 progress) const {
	const auto origin = position + anchor(progress);
	const auto draw = [&](const Frame &frame) {
		p.drawImage(origin + frame.bounds().topLeft(), frame.image);
	};
	if (!blend) {
		draw(from);
		return;
	}
	const auto opacity = p.opacity();
	p.setOpacity(opacity * (1. - progress));
	draw(from);
	p.setOpacity(opacity * progress);
	draw(to);
	p.setOpacity(opacity);
}

float64 ChatFiltersTransition::visibility(
		const Motion &motion,
		float64 progress) const {
	auto result = motion.opacity(progress);
	const auto position = motion.center(progress);
	for (const auto &above : ranges::views::reverse(_motions)) {
		if (&above == &motion) {
			break;
		}
		const auto before = motion.from.center - above.from.center;
		const auto after = motion.to.center - above.to.center;
		if (QPoint::dotProduct(before, after) >= 0) {
			continue;
		}
		const auto delta = position - above.center(progress);
		const auto distance = delta.manhattanLength();
		const auto size = motion.from.image.deviceIndependentSize();
		const auto span = std::min({
			float64(before.manhattanLength()),
			float64(after.manhattanLength()),
			before.x() ? size.width() : size.height(),
		});
		const auto fade = std::clamp(2. * distance / span - 1., 0., 1.);
		result = std::min(result, fade);
	}
	return result;
}

ChatFiltersTransition::Frames ChatFiltersTransition::current(
		float64 progress) const {
	auto result = Frames();
	for (const auto &motion : _motions) {
		auto &item = result.emplace_back(motion.from);
		item.center = motion.center(progress);
		item.opacity = visibility(motion, progress);
		item.anchor = QPoint();
		if (motion.blend) {
			const auto bounds = motion.from.bounds().united(
				motion.to.bounds());
			const auto anchor = motion.anchor(progress);
			item.center += rect::center(bounds) + anchor;
			const auto ratio = item.image.devicePixelRatio();
			item.image = QImage(
				bounds.size() * ratio,
				QImage::Format_ARGB32_Premultiplied);
			item.image.setDevicePixelRatio(ratio);
			item.image.fill(Qt::transparent);
			auto p = QPainter(&item.image);
			motion.paint(p, -bounds.topLeft() - anchor, progress);
		}
	}
	return result;
}

void ChatFiltersTransition::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	p.fillRect(rect(), _background);
	p.translate(_scroll->widget()->pos());
	const auto progress = _animation.value(1.);
	for (const auto &motion : _motions) {
		p.setOpacity(visibility(motion, progress));
		motion.paint(p, motion.center(progress), progress);
	}
}

} // namespace Ui
