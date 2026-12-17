/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "storage/details/storage_secret_chat_keystore.h"

#include "base/bytes.h"

#include <QtCore/QLockFile>

namespace Storage::details {

std::unique_ptr<QLockFile> LockSecretChatStore(const QString &basePath) {
	auto lock = std::make_unique<QLockFile>(
		basePath + u"secret-chats.db.lock"_q);
	lock->setStaleLockTime(0);
	if (!lock->tryLock()) {
		return nullptr;
	}
	return lock;
}

QByteArray GenerateKeystoreSecret() {
	auto random = QByteArray(int(kKeystoreSecretSize), Qt::Uninitialized);
	bytes::set_random(bytes::make_detached_span(random));
	return random;
}

[[nodiscard]] bool RemoveSecretChatKeystoreElements(
		const QString &basePath,
		const std::vector<QByteArray> &elements) {
	if (elements.empty()) {
		return true;
	}
	const auto keystore = CreateOsKeystore(basePath);
	if (!keystore) {
		return true;
	}
	auto removed = true;
	for (const auto &element : elements) {
		if (!keystore->remove(element)
			|| !keystore->confirmsAbsent(element)) {
			removed = false;
		}
	}
	return removed;
}

[[nodiscard]] bool RemoveSecretChatKeystoreElement(const QString &basePath) {
	return RemoveSecretChatKeystoreElements(
		basePath,
		ReadSecretChatKeystoreElements(basePath));
}

} // namespace Storage::details

