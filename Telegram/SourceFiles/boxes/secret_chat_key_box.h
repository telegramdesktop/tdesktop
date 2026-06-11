/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

class SecretChatData;

namespace Ui {
class GenericBox;
} // namespace Ui

[[nodiscard]] QImage SecretChatKeyImage(const QByteArray &keyHash, int size);

void SecretChatKeyBox(
	not_null<Ui::GenericBox*> box,
	not_null<SecretChatData*> chat);
