/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/basic_types.h"

#include <QtCore/QRect>

#include <vector>

namespace Ui::Declarative {

struct Item {
	QSize minimum = { 0, 0 };
	Qt::Orientations expand;
	Fn<void(QRect, bool)> place;
	bool compact = false;
};

struct Line {
	QMargins padding;
	int spacing = 0;
	std::vector<Item> children;
};

[[nodiscard]] Item Row(Line line);
[[nodiscard]] Item Column(Line line);
[[nodiscard]] Item Stack(std::vector<Item> children);
[[nodiscard]] Item Padding(QMargins padding, Item child);
[[nodiscard]] Item Flexible(
	Item child,
	Qt::Orientations expand = Qt::Horizontal | Qt::Vertical);
[[nodiscard]] Item Spacer();
[[nodiscard]] Item CenterWhenNarrow(Item child);

} // namespace Ui::Declarative
