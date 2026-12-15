/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "storage/details/storage_secret_chat_keystore.h"

#include "base/bytes.h"

namespace Storage::details {

QByteArray GenerateKeystoreSecret() {
	auto random = QByteArray(int(kKeystoreSecretSize), Qt::Uninitialized);
	bytes::set_random(bytes::make_detached_span(random));
	return random;
}

[[nodiscard]] bool RemoveSecretChatKeystoreElement(const QString &basePath) {
	const auto keystore = CreateOsKeystore(basePath);
	if (!keystore) {
		return true;
	}
	const auto element = SecretChatKeystoreElement(basePath);
	return keystore->remove(element)
		&& keystore->confirmsAbsent(element);
}

} // namespace Storage::details
