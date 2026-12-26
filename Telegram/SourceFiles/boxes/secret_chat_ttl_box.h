/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "secret_chats/secret_chats_timer.h"

class SecretChatData;

namespace Ui {
class GenericBox;
class Show;
} // namespace Ui

void ShowSecretChatTtlBox(
	std::shared_ptr<Ui::Show> show,
	not_null<SecretChatData*> peer);

void SecretChatTtlBox(
	not_null<Ui::GenericBox*> box,
	TimeId current,
	Fn<void(TimeId)> save);

void SecretChatSendTtlBox(
	not_null<Ui::GenericBox*> box,
	TimeId current,
	Fn<void(TimeId)> save);
