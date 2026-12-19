/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/basic_types.h"
#include "base/bytes.h"

namespace Storage::details {

class SecretChatKeystore {
public:
	using BeforeCreate = Fn<bool(const QByteArray&)>;

	virtual ~SecretChatKeystore() = default;

	[[nodiscard]] virtual bool allowsLocalKey() const {
		return false;
	}

	[[nodiscard]] virtual std::optional<QByteArray> loadOrCreate(
		const QByteArray &element,
		bool allowCreate = false,
		BeforeCreate beforeCreate = nullptr) = 0;

	[[nodiscard]] virtual bool confirmsAbsent(
		const QByteArray &element) = 0;

	[[nodiscard]] virtual bool permanentlyUnavailable(
			const QByteArray &element) {
		return confirmsAbsent(element);
	}

	[[nodiscard]] virtual bool remove(const QByteArray &element) = 0;

};


[[nodiscard]] std::vector<QByteArray> ReadSecretChatKeystoreElements(
	const QString &basePath);

[[nodiscard]] bool RemoveSecretChatMasterFiles(const QString &basePath);

enum class SecretChatMasterMode {
	Locked,
	OsKeystore,
	LocalKey,
};

class SecretChatMasterKey final {
public:
	SecretChatMasterKey(
		const QString &basePath,
		std::unique_ptr<SecretChatKeystore> keystore,
		bool requireExisting = false);
	~SecretChatMasterKey();

	SecretChatMasterKey(SecretChatMasterKey &&other) = default;
	SecretChatMasterKey &operator=(SecretChatMasterKey &&other) noexcept;

	[[nodiscard]] bool loadOrCreate(const QByteArray &profileSecret);
	[[nodiscard]] SecretChatMasterMode mode() const;
	[[nodiscard]] bool permanentFailure() const;
	[[nodiscard]] QByteArray subkey(const QByteArray &identity) const;

private:
	[[nodiscard]] bool create(const QByteArray &profileSecret, bool system);
	[[nodiscard]] QByteArray open(
		const QByteArray &record,
		const QByteArray &anchor,
		const QByteArray &profileSecret,
		const QByteArray &osSecret) const;

	QString _basePath;
	std::unique_ptr<SecretChatKeystore> _keystore;
	bool _requireExisting = false;
	bool _permanentFailure = false;
	SecretChatMasterMode _mode = SecretChatMasterMode::Locked;
	QByteArray _key;

};

} // namespace Storage::details
