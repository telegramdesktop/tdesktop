/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "ui/effects/animations.h"

#include <QtCore/QRect>

#include <map>
#include <vector>

namespace Ui::Declarative {

struct Transition {
	QPoint enter;
	QPoint exit;
	crl::time duration = 0;
	anim::transition easing = anim::linear;
};

class AnimatedLayout final {
public:
	struct Target {
		int key = 0;
		QRect rect;

		bool operator==(const Target &) const = default;
	};
	enum class Phase { Present, Leaving, Removed };
	struct Frame {
		QRect rect;
		float64 opacity = 0.;
		Phase phase = Phase::Present;

		bool operator==(const Frame &) const = default;
	};

	AnimatedLayout(Transition transition, Fn<void(int, Frame)> place);

	void set(std::vector<Target> targets, anim::type animated);

private:
	struct Entry {
		Frame from;
		Frame current;
		QRect target;
	};

	void step(float64 progress, bool force);

	const Transition _transition;
	const Fn<void(int, Frame)> _place;
	std::vector<Target> _targets;
	std::map<int, Entry> _entries;
	Animations::Simple _animation;

};

} // namespace Ui::Declarative
