/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

namespace Main {
class Session;
} // namespace Main

namespace Ui {
struct PreparedList;
} // namespace Ui

class VideoEditorHint final {
public:
	[[nodiscard]] QString text(
		not_null<Main::Session*> session,
		const Ui::PreparedList &list) const;
	void opened(not_null<Main::Session*> session);

private:
	bool _opened = false;

};
