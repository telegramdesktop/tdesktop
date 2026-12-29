/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "layout/layout_position.h"

#include <QtCore/qnamespace.h>
#include <cstdint>
#include <optional>
#include <vector>

namespace ChatHelpers {

#ifdef Q_OS_MACOS
inline constexpr auto kPanelControl = Qt::MetaModifier;
inline constexpr auto kPanelControlKey = Qt::Key_Meta;
#else
inline constexpr auto kPanelControl = Qt::ControlModifier;
inline constexpr auto kPanelControlKey = Qt::Key_Control;
#endif

[[nodiscard]] int PanelTabIndex(
	int key,
	Qt::KeyboardModifiers mods,
	int count,
	int active);

[[nodiscard]] bool IsGridMoveKey(int key, bool searchFocused);

struct GridRow {
	int section = 0;
	int start = 0;
	int count = 0;
	int y = 0;
};

struct GridCell {
	int section = 0;
	int index = 0;
};

[[nodiscard]] std::optional<GridCell> MoveGridSelection(
	int key,
	const std::vector<GridRow> &rows,
	std::optional<GridCell> selected,
	int visibleTop,
	int page,
	bool rtl);

template <typename Sets, typename Document>
[[nodiscard]] std::optional<GridCell> FindGridSticker(
		const Sets &sets,
		std::uint64_t setId,
		Document document,
		int columns) {
	for (auto section = 0; section != int(sets.size()); ++section) {
		const auto &set = sets[section];
		if (set.id != setId) {
			continue;
		}
		for (auto i = 0; i != int(set.stickers.size()); ++i) {
			if (set.externalLayout && i == columns) {
				break;
			} else if (set.stickers[i].document == document) {
				return GridCell{ section, i };
			}
		}
	}
	return std::nullopt;
}

template <typename Mosaic>
[[nodiscard]] int MoveMosaicSelection(
		const Mosaic &mosaic,
		int key,
		int selected,
		int visibleTop,
		int page,
		bool rtl) {
	if (mosaic.empty()) {
		return -1;
	}
	const auto last = mosaic.rowsCount() - 1;
	const auto end = [&](int row) {
		auto column = 0;
		while (mosaic.maybeItemAt(row, column + 1)) {
			++column;
		}
		return Layout::PositionToIndex(row, column);
	};
	if (key == Qt::Key_End) {
		return end(last);
	} else if (key == Qt::Key_Home) {
		return Layout::PositionToIndex(0, 0);
	} else if (!mosaic.maybeItemAt(selected)) {
		const auto first = mosaic.findByPoint({ 0, visibleTop }).index;
		if (key != Qt::Key_Up
			&& key != Qt::Key_PageDown
			&& key != Qt::Key_PageUp) {
			return first;
		}
		selected = first;
	}
	const auto [row, column] = Layout::IndexToPosition(selected);
	if (key == Qt::Key_Left || key == Qt::Key_Right) {
		if ((key == Qt::Key_Right) != rtl) {
			return mosaic.maybeItemAt(row, column + 1)
				? Layout::PositionToIndex(row, column + 1)
				: (row < last)
				? Layout::PositionToIndex(row + 1, 0)
				: selected;
		}
		return column
			? Layout::PositionToIndex(row, column - 1)
			: row ? end(row - 1) : selected;
	}
	const auto rect = mosaic.findRect(selected);
	const auto centerY = rect.y() + rect.height() / 2;
	const auto y = (key == Qt::Key_Up)
		? rect.top() - 1
		: (key == Qt::Key_Down)
		? rect.top() + mosaic.rowHeightAt(row)
		: centerY + ((key == Qt::Key_PageUp) ? -page : page);
	return mosaic.findByPoint({ rect.x() + rect.width() / 2, y }).index;
}

} // namespace ChatHelpers
