/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "ui/controls/declarative_animated_layout.h"

namespace Ui::Declarative {

AnimatedLayout::AnimatedLayout(
	Transition transition,
	Fn<void(int, Frame)> place)
: _transition(std::move(transition))
, _place(std::move(place)) {
}

void AnimatedLayout::set(std::vector<Target> targets, anim::type animated) {
	const auto animate = (animated == anim::type::normal)
		&& (_transition.duration > 0);
	if (animate && targets == _targets) {
		return;
	}
	_targets = std::move(targets);
	for (auto &[key, entry] : _entries) {
		entry.from = entry.current;
		if (entry.from.phase == Phase::Present) {
			entry.target = entry.from.rect.translated(_transition.exit);
		}
		entry.current.phase = Phase::Leaving;
	}
	for (const auto &[key, rect] : _targets) {
		auto [i, added] = _entries.try_emplace(key);
		auto &entry = i->second;
		Expects(added || entry.current.phase == Phase::Leaving);
		if (added) {
			entry.from.rect = rect.translated(_transition.enter);
		}
		entry.target = rect;
		entry.current.phase = Phase::Present;
	}
	_animation.stop();
	if (!animate) {
		step(1., true);
		return;
	}
	step(0., true);
	_animation.start(
		[=](float64 progress) { step(progress, false); },
		0.,
		1.,
		_transition.duration,
		_transition.easing);
}

void AnimatedLayout::step(float64 progress, bool force) {
	for (auto i = _entries.begin(); i != _entries.end();) {
		auto &entry = i->second;
		auto &frame = entry.current;
		const auto leaving = (frame.phase == Phase::Leaving);
		const auto targetOpacity = leaving ? 0. : 1.;
		const auto previous = frame;
		if (progress == 1.) {
			frame.rect = entry.target;
			frame.opacity = targetOpacity;
			if (leaving) {
				frame.phase = Phase::Removed;
			}
		} else {
			const auto &from = entry.from.rect;
			const auto &to = entry.target;
			const auto interpolate = [=](int a, int b) {
				return (a == b) ? a : anim::interpolate(a, b, progress);
			};
			frame.rect = QRect(
				interpolate(from.x(), to.x()),
				interpolate(from.y(), to.y()),
				interpolate(from.width(), to.width()),
				interpolate(from.height(), to.height()));
			const auto opacity = entry.from.opacity;
			frame.opacity = std::clamp(
				opacity + (targetOpacity - opacity) * progress,
				0.,
				1.);
		}
		if (force || frame != previous) {
			_place(i->first, frame);
		}
		if (frame.phase == Phase::Removed) {
			i = _entries.erase(i);
		} else {
			++i;
		}
	}
}

} // namespace Ui::Declarative
