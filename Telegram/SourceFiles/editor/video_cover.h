/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

namespace ChatHelpers {
class Show;
} // namespace ChatHelpers

namespace Ui {
struct PreparedFile;
struct PreparedList;
} // namespace Ui

namespace Editor {

enum class CoverSource : uchar {
	File,
	Clipboard,
};

void EditVideoCover(
	not_null<QWidget*> parent,
	std::shared_ptr<ChatHelpers::Show> show,
	CoverSource source,
	QSize dimensions,
	Fn<void(Ui::PreparedFile&&)> done);

void EditPreparedVideoCover(
	not_null<QWidget*> parent,
	std::shared_ptr<ChatHelpers::Show> show,
	CoverSource source,
	not_null<Ui::PreparedList*> list,
	int index,
	Fn<void()> done);

} // namespace Editor
