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

	void setSilent() {
		_access = Access::Silent;
	}

	[[nodiscard]] bool cancelled() const {
		return _access == Access::Cancelled;
	}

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

	[[nodiscard]] virtual bool allowsReset(const QByteArray &element) {
		return permanentlyUnavailable(element);
	}

	[[nodiscard]] virtual bool remove(const QByteArray &element) = 0;

protected:
	[[nodiscard]] bool silent() const {
		return _access == Access::Silent;
	}

	void cancel() {
		_access = Access::Cancelled;
	}

private:
	enum class Access {
		Interactive,
		Silent,
		Cancelled,
	};
	Access _access = Access::Interactive;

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

	[[nodiscard]] bool loadOrCreate(
		const QByteArray &profileSecret,
		bool *requireKeystore = nullptr);
	[[nodiscard]] SecretChatMasterMode mode() const;
	[[nodiscard]] bool permanentFailure() const;
	[[nodiscard]] bool resetAllowed() const;
	[[nodiscard]] bool cancelled() const {
		return _keystore && _keystore->cancelled();
	}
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
	bool _resetAllowed = false;
	SecretChatMasterMode _mode = SecretChatMasterMode::Locked;
	QByteArray _key;

};

} // namespace Storage::details
