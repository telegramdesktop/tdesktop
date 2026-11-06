/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/bytes.h"

namespace Storage::details {

class SecretChatKeystore {
public:
	virtual ~SecretChatKeystore() = default;

	[[nodiscard]] virtual std::optional<QByteArray> loadOrCreate(
		const QByteArray &element,
		bool allowCreate = false) = 0;

	virtual void remove(const QByteArray &element) = 0;
};

[[nodiscard]] std::unique_ptr<SecretChatKeystore> CreateOsKeystore(
	const QString &basePath);

[[nodiscard]] std::unique_ptr<SecretChatKeystore> CreateFallbackKeystore(
	const QString &basePath);

[[nodiscard]] QByteArray SecretChatKeystoreElement(const QString &basePath);

void RemoveSecretChatKeystoreElement(const QString &basePath);

enum class SecretChatMasterMode {
	Locked,
	OsKeystore,
	FileFallback,
};

class SecretChatMasterKey final {
public:
	SecretChatMasterKey(
		const QString &basePath,
		std::unique_ptr<SecretChatKeystore> keystore,
		bool osKeystore);

	[[nodiscard]] bool loadOrCreate();

	[[nodiscard]] SecretChatMasterMode mode() const;

	[[nodiscard]] QByteArray subkey(const QByteArray &identity) const;

private:
	[[nodiscard]] QByteArray wrapKey(
		const QByteArray &secret,
		const QByteArray &salt) const;
	[[nodiscard]] QByteArray macKey(
		const QByteArray &secret,
		const QByteArray &salt) const;
	[[nodiscard]] QByteArray elementId() const;
	[[nodiscard]] bool writeWrapped(
		const QByteArray &keystoreSecret,
		bool osKeystore);

	QString _basePath;
	std::unique_ptr<SecretChatKeystore> _keystore;
	bool _osKeystore = false;
	SecretChatMasterMode _mode = SecretChatMasterMode::Locked;
	QByteArray _key;

};

} // namespace Storage::details
