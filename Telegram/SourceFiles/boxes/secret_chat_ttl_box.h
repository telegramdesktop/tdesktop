/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

namespace Ui {
class GenericBox;
} // namespace Ui

struct SecretChatTtlParts {
	int days = 0;
	int hours = 0;
	int minutes = 0;
	int seconds = 0;
};

[[nodiscard]] SecretChatTtlParts SecretChatTtlPartsFrom(TimeId ttl);
[[nodiscard]] TimeId SecretChatTtlSeconds(SecretChatTtlParts parts);

void SecretChatTtlBox(
	not_null<Ui::GenericBox*> box,
	TimeId current,
	Fn<void(TimeId)> save);

void SecretChatSendTtlBox(
	not_null<Ui::GenericBox*> box,
	TimeId current,
	Fn<void(TimeId)> save);
