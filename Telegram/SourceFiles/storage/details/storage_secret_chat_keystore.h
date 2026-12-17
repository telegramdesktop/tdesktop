/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "storage/details/storage_secret_chat_master.h"

#include <memory>

class QLockFile;

namespace Storage::details {

inline constexpr auto kKeystoreSecretSize = int64(32);

[[nodiscard]] std::unique_ptr<QLockFile> LockSecretChatStore(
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

