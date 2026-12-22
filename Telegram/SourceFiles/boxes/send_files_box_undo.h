/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "ui/chat/attach/attach_prepare.h"

namespace Ui {
class InputField;
} // namespace Ui

namespace SendFiles {

class RemovedFile final {
public:
	void take(
		Ui::PreparedList &list,
		int index,
		not_null<Ui::InputField*> field);
	void restore(
		Ui::PreparedList &list,
		int index,
		not_null<Ui::InputField*> field);
	[[nodiscard]] TextWithEntities text() const;
	[[nodiscard]] const Ui::PreparedList &files() const {
		return _files;
	}

private:
	Ui::PreparedList _files;
	int64 _previousId = 0;
	TextWithTags _caption;
	std::optional<TextWithTags> _previousField;

};

} // namespace SendFiles
