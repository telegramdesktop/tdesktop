/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "chat_helpers/emoji_list_widget_keyboard.h"

#include "chat_helpers/emoji_list_widget.h"
#include "ui/controls/tabbed_search.h"

namespace ChatHelpers {

auto MoveEmojiKeyboardSelection(
		int key,
		const std::vector<EmojiKeyboardRow> &rows,
		std::optional<EmojiKeyboardCell> selected,
		int columns,
		int page,
		bool rtl)
-> std::optional<EmojiKeyboardCell> {
	if (rows.empty()) {
		return std::nullopt;
	}
	const auto found = std::find_if(
		rows.begin(),
		rows.end(),
		[&](const EmojiKeyboardRow &row) {
			return selected
				&& row.section == selected->section
				&& selected->index >= row.start
				&& selected->index < row.start + row.count;
		});
	const auto hasCurrent = found != rows.end();
	const auto current = int(found - rows.begin());
	const auto last = int(rows.size()) - 1;
	const auto column = hasCurrent ? (selected->index % columns) : 0;
	auto row = hasCurrent ? current : 0;
	auto nextColumn = column;
	if (key == Qt::Key_Home) {
		row = 0;
		nextColumn = 0;
	} else if (key == Qt::Key_End) {
		row = last;
		nextColumn = rows[last].count - 1;
	} else if (hasCurrent
		&& (key == Qt::Key_PageUp || key == Qt::Key_PageDown)) {
		const auto direction = (key == Qt::Key_PageUp) ? -1 : 1;
		const auto target = rows[row].y + direction * page;
		const auto next = std::lower_bound(
			rows.begin(),
			rows.end(),
			target,
			[](const EmojiKeyboardRow &row, int y) { return row.y < y; });
		row = std::clamp(int(next - rows.begin()), 0, last);
	} else if (hasCurrent && key == Qt::Key_Up) {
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
	return EmojiKeyboardCell{ .section = target.section, .index = index };
}

QRect EmojiListWidget::moveKeyboardSelection(int key) {
	const auto rows = keyboardRows();
	const auto selected = _keyboardSelection
		? std::get_if<OverEmoji>(&_selected)
		: nullptr;
	const auto current = selected
		? std::make_optional(
			EmojiKeyboardCell{ selected->section, selected->index })
		: std::nullopt;
	const auto next = MoveEmojiKeyboardSelection(
		key,
		rows,
		current,
		_columnCount,
		getVisibleBottom() - getVisibleTop(),
		rtl());
	if (!next) {
		clearKeyboardSelection();
		return {};
	}
	_keyboardSelection = true;
	setSelected(OverEmoji{ .section = next->section, .index = next->index });
	return emojiRect(next->section, next->index);
}

bool EmojiListWidget::focusSearch() {
	if (!_search) {
		return false;
	}
	clearKeyboardSelection();
	scrollTo(0);
	_search->stealFocus();
	return true;
}

void EmojiListWidget::clearKeyboardSelection() {
	if (_keyboardSelection) {
		clearSelection();
	}
}

void EmojiListWidget::activateKeyboardSelection() {
	if (!_keyboardSelection) {
		return;
	}
	if (const auto over = std::get_if<OverEmoji>(&_selected)) {
		if (over->section < sectionsCount()) {
			const auto info = sectionInfo(over->section);
			if (over->index < info.count
				&& over->index < info.rowsCount * _columnCount) {
				ensureLoaded(over->section);
				activateEmoji(*over);
			}
		}
	}
}

} // namespace ChatHelpers
