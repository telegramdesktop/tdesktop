/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

namespace Ui {
class InputField;
} // namespace Ui

namespace ChatHelpers {

struct FileChosen;

void InsertEmojiFromPicker(
	not_null<Ui::InputField*> field,
	const FileChosen &chosen);
[[nodiscard]] bool HasEmojiFromPack(not_null<Ui::InputField*> field);

} // namespace ChatHelpers
