/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "chat_helpers/tabbed_grid_navigation.h"

#include <algorithm>

namespace ChatHelpers {

int PanelTabIndex(
		int key,
		Qt::KeyboardModifiers mods,
		int count,
		int active) {
	if (count < 2) {
		return -1;
	} else if (mods == Qt::ControlModifier && key == Qt::Key_PageUp) {
		return (active + count - 1) % count;
	} else if (mods == Qt::ControlModifier && key == Qt::Key_PageDown) {
		return (active + 1) % count;
	} else if ((mods & ~Qt::KeypadModifier) != kPanelControl
		|| key < Qt::Key_1
		|| key > Qt::Key_9) {
		return -1;
	}
	const auto index = key - Qt::Key_1;
	return (index < count) ? index : -1;
}

bool IsGridMoveKey(int key, bool searchFocused) {
	switch (key) {
	case Qt::Key_Tab:
	case Qt::Key_Backtab:
	case Qt::Key_PageUp:
	case Qt::Key_PageDown:
	case Qt::Key_Down:
		return true;
	case Qt::Key_Up:
	case Qt::Key_Left:
	case Qt::Key_Right:
	case Qt::Key_Home:
	case Qt::Key_End:
		return !searchFocused;
	default:
		return false;
	}
}

std::optional<GridCell> MoveGridSelection(
		int key,
		const std::vector<GridRow> &rows,
		std::optional<GridCell> selected,
		int visibleTop,
		int page,
		bool rtl) {
	if (rows.empty()) {
		return std::nullopt;
	}
	const auto found = std::find_if(
		rows.begin(),
		rows.end(),
		[&](const GridRow &row) {
			return selected
				&& row.section == selected->section
				&& selected->index >= row.start
				&& selected->index < row.start + row.count;
		});
	const auto hasCurrent = found != rows.end();
	const auto current = int(found - rows.begin());
	const auto last = int(rows.size()) - 1;
	const auto column = hasCurrent ? (selected->index - found->start) : 0;
	const auto rowAt = [&](int y) {
		const auto next = std::lower_bound(
			rows.begin(),
			rows.end(),
			y,
			[](const GridRow &row, int y) { return row.y < y; });
		return std::min(int(next - rows.begin()), last);
	};
	auto row = hasCurrent ? current : rowAt(visibleTop);
	auto nextColumn = column;
	if (key == Qt::Key_Home) {
		row = 0;
		nextColumn = 0;
	} else if (key == Qt::Key_End) {
		row = last;
		nextColumn = rows[last].count - 1;
	} else if (key == Qt::Key_PageUp || key == Qt::Key_PageDown) {
		const auto direction = (key == Qt::Key_PageUp) ? -1 : 1;
		const auto target = rows[row].y + direction * page;
		row = (direction < 0)
			? std::min(std::max(row - 1, 0), rowAt(target))
			: rowAt(target);
	} else if (key == Qt::Key_Up) {
		row = std::max(row - 1, 0);
	} else if (hasCurrent && key == Qt::Key_Down) {
		row = std::min(row + 1, last);
	} else if (hasCurrent) {
		const auto forward = (key == Qt::Key_Right) != rtl;
		nextColumn += forward ? 1 : -1;
		if (nextColumn >= rows[row].count && row < last) {
			++row;
			nextColumn = 0;
		} else if (nextColumn < 0 && row > 0) {
			--row;
			nextColumn = rows[row].count - 1;
		}
	}
	const auto &target = rows[row];
	const auto index = target.start
		+ std::clamp(nextColumn, 0, target.count - 1);
	return GridCell{ .section = target.section, .index = index };
}

} // namespace ChatHelpers
