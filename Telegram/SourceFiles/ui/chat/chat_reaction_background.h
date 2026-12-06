/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include <QtGui/QColor>
#include <QtGui/QImage>

#include <array>

namespace Ui {

struct ReactionBackgroundCache {
	struct Entry {
		QColor color;
		int height = 0;
		int ratio = 0;
		qreal opacity = 0.;
		QImage caps;
		QColor middle;
	};
	std::array<Entry, 8> entries;
	size_t next = 0;
};

} // namespace Ui
