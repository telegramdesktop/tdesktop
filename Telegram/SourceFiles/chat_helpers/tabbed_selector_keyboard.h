/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "ui/effects/animations.h"

namespace ChatHelpers {

struct KeyboardHighlight {
	void moveTo(QRect rect, Fn<void(QRect)> repaint);
	[[nodiscard]] QRect current() const;

	QPoint pointer;
	QRect from;
	QRect target;
	Ui::Animations::Simple animation;
};

} // namespace ChatHelpers
