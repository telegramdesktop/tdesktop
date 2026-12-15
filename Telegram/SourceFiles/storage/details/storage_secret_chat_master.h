/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/basic_types.h"
#include "base/bytes.h"

#include <vector>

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

	[[nodiscard]] virtual bool remove(const QByteArray &element) = 0;

};

[[nodiscard]] QByteArray SecretChatKeystoreElement(const QString &basePath);

[[nodiscard]] bool RemoveSecretChatMasterFiles(const QString &basePath);

enum class SecretChatMasterMode {
	Locked,
	OsKeystore,
	Passcode,
	LocalKey,
};

class SecretChatMasterKey final {
public:
	enum class PasscodeFallback {
		Deny,
		Allow,
	};

	SecretChatMasterKey(
		const QString &basePath,
		std::unique_ptr<SecretChatKeystore> keystore,
		bool osKeystore,
		bool requireExisting = false);
	~SecretChatMasterKey();

	SecretChatMasterKey(SecretChatMasterKey &&other) = default;
	SecretChatMasterKey &operator=(SecretChatMasterKey &&other) noexcept;

	[[nodiscard]] bool loadOrCreate(
		const QByteArray &passcodeSecret = QByteArray(),
		bool allowUnwritten = true,
		bool dropPasscodeWrappers = false,
		const QByteArray &localSecret = {},
		PasscodeFallback fallback = PasscodeFallback::Deny);

	[[nodiscard]] SecretChatMasterMode mode() const;

	[[nodiscard]] bool addPasscodeWrapper(
		const QByteArray &passcodeSecret,
		bool &added);

	[[nodiscard]] bool addOsKeystoreWrapper();
	[[nodiscard]] bool chooseProtection(SecretChatMasterMode mode, const
		QByteArray &passcode);
	[[nodiscard]] static std::optional<SecretChatMasterMode>
		SelectedProtection(const QString &basePath);
	[[nodiscard]] bool dropOsKeystoreWrapper();
	[[nodiscard]] bool dropPasscodeWrapper(
		const QByteArray &passcodeSecret);

	[[nodiscard]] static std::vector<qint32> WrapperTypes(
		const QString &basePath);
	[[nodiscard]] static bool FileHasPasscodeWrapper(
		const QString &basePath);
	[[nodiscard]] static bool FileRequiresPasscode(
		const QString &basePath,
		std::unique_ptr<SecretChatKeystore> keystore);

	[[nodiscard]] QByteArray subkey(const QByteArray &identity) const;

private:
	struct Wrapper final {
		qint32 type = 0;
		QByteArray salt;
		QByteArray iv;
		QByteArray sealed;
		QByteArray tag;

		friend bool operator==(
			const Wrapper &,
			const Wrapper &) = default;
	};

	[[nodiscard]] QByteArray wrapKey(
		qint32 type,
		const QByteArray &secret,
		const QByteArray &salt) const;
	[[nodiscard]] QByteArray macKey(
		qint32 type,
		const QByteArray &secret,
		const QByteArray &salt) const;
	[[nodiscard]] QByteArray wrapperMacData(
		const Wrapper &wrapper) const;
	[[nodiscard]] Wrapper sealWrapper(
		qint32 type,
		const QByteArray &secret) const;
	[[nodiscard]] bool opensWrapper(
		const Wrapper &wrapper,
		const QByteArray &secret) const;
	[[nodiscard]] QByteArray elementId() const;
	[[nodiscard]] bool writeWrappers(
		const std::vector<Wrapper> &wrappers);
	void wipeSecrets();

	QString _basePath;
	std::unique_ptr<SecretChatKeystore> _keystore;
	bool _explicitProtection = false;
	bool _osKeystore = false;
	bool _requireExisting = false;
	SecretChatMasterMode _mode = SecretChatMasterMode::Locked;
	qint32 _generation = 0;
	QByteArray _key;
	QByteArray _osSecret;
	QByteArray _passcodeSecret;
	std::vector<Wrapper> _wrappers;

};

} // namespace Storage::details
