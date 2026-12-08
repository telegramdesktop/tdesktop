/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include <optional>
#include <vector>

namespace ChatHelpers {

struct EmojiKeyboardRow {
	int section = 0;
	int start = 0;
	int count = 0;
	int y = 0;
};

struct EmojiKeyboardCell {
	int section = 0;
	int index = 0;
};

[[nodiscard]] auto MoveEmojiKeyboardSelection(
	int key,
	const std::vector<EmojiKeyboardRow> &rows,
	std::optional<EmojiKeyboardCell> selected,
	int columns,
	int page,
	bool rtl)
-> std::optional<EmojiKeyboardCell>;

} // namespace ChatHelpers
