/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "storage/storage_domain_secret_chats.h"

#include "base/openssl_help.h"
#include "main/main_account.h"
#include "main/main_domain.h"
#include "storage/storage_account.h"
#include "storage/storage_domain.h"

namespace Storage {

QByteArray Domain::deriveSecretChatsPasscodeSecret(
		const MTP::AuthKeyPtr &wrapKey) {
	if (!wrapKey) {
		return {};
	}
	constexpr auto kInfo = "tprivate scmk passcode v1";
	const auto mac = openssl::HmacSha256(
		wrapKey->data(),
		bytes::const_span(
			reinterpret_cast<const bytes::type*>(kInfo),
			sizeof(kInfo) - 1));
	return QByteArray(
		reinterpret_cast<const char*>(mac.data()),
		mac.size());
}

bool Domain::secretChatsAddPasscodeWrapper(
		const QByteArray &newSecret) {
	if (newSecret.isEmpty()) {
		return false;
	}
	for (const auto &entry : _owner->accounts()) {
		if (!entry.account->local().secretChatsAddPasscodeWrapper(
				_secretChatsPasscodeSecret,
				newSecret)) {
			return false;
		}
	}
	return true;
}

bool Domain::secretChatsRefreshWrappers(const QByteArray &secret) {
	for (const auto &entry : _owner->accounts()) {
		if (!entry.account->local().secretChatsRefreshWrappers(
			secret)) {
			return false;
		}
	}
	return true;
}

bool Domain::secretChatsAddOsKeystoreWrapper() {
	for (const auto &entry : _owner->accounts()) {
		if (!entry.account->local().secretChatsAddOsKeystoreWrapper(
				_secretChatsPasscodeSecret)) {
			return false;
		}
	}
	return true;
}

bool Domain::secretChatsRequirePasscode() const {
	for (const auto &entry : _owner->accounts()) {
		if (entry.account->local().secretChatsRequiresPasscode()) {
			return true;
		}
	}
	return false;
}

void RetrySecretChatMasters(not_null<Main::Domain*> owner) {
	for (const auto &entry : owner->accounts()) {
		entry.account->local().retrySecretChatMaster();
	}
}

void Domain::retrySecretChatMasters() {
	RetrySecretChatMasters(_owner);
}

} // namespace Storage
