/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "storage/details/storage_secret_chat_master.h"

#include <memory>

namespace Storage::details {

inline constexpr auto kKeystoreSecretSize = int64(32);

class SecretChatStoreLock final {
public:
	SecretChatStoreLock() = default;
	SecretChatStoreLock(const SecretChatStoreLock &) = delete;
	SecretChatStoreLock &operator=(const SecretChatStoreLock &) = delete;
	~SecretChatStoreLock();

	[[nodiscard]] static std::unique_ptr<SecretChatStoreLock> Acquire(
		const QString &basePath);
	[[nodiscard]] static std::unique_ptr<SecretChatStoreLock> AcquirePath(
		const QString &path);

private:
#ifdef Q_OS_WIN
	void *_handle = nullptr;
#else
	int _fd = -1;
#endif
};

[[nodiscard]] std::unique_ptr<SecretChatStoreLock> LockSecretChatStore(
	const QString &basePath);

[[nodiscard]] QByteArray GenerateKeystoreSecret();

[[nodiscard]] std::unique_ptr<SecretChatKeystore> CreateAccountKeystore(
	const QString &basePath);

[[nodiscard]] std::unique_ptr<SecretChatKeystore> CreateOsKeystore(
	const QString &basePath);

[[nodiscard]] bool RemoveSecretChatKeystoreElements(
	const QString &basePath,
	const std::vector<QByteArray> &elements);

[[nodiscard]] bool RemoveSecretChatKeystoreElement(const QString &basePath);

} // namespace Storage::details

