/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

class UserData;

namespace InlineBots {

void GrantEmojiStatusAccess(
	not_null<UserData*> bot,
	QWidget *parent,
	Fn<void(bool)> report);

} // namespace InlineBots
