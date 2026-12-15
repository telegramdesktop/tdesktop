/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "storage/details/storage_secret_chat_keystore.h"

namespace Storage::details {

std::unique_ptr<SecretChatKeystore> CreateOsKeystore(const QString &) {
	return nullptr;
}

std::unique_ptr<SecretChatKeystore> CreateAccountKeystore(const QString &) {
	return nullptr;
}

} // namespace Storage::details
