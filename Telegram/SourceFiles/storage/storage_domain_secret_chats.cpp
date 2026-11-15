/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "storage/storage_domain_secret_chats.h"

#include "main/main_account.h"
#include "main/main_domain.h"
#include "secret_chats/secret_chats_encryption.h"
#include "storage/storage_account.h"
#include "storage/storage_domain.h"

namespace Storage {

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

bool Domain::secretChatsAddOsKeystoreWrappers(
		std::vector<not_null<Account*>> &added) {
	for (const auto &entry : _owner->accounts()) {
		auto &local = entry.account->local();
		auto addedWrapper = false;
		if (!local.secretChatsAddOsKeystoreWrapper(
				_secretChatsPasscodeSecret,
				addedWrapper)) {
			local.secretChatsDropOsKeystoreWrapper(
				_secretChatsPasscodeSecret);
			secretChatsDropOsKeystoreWrappers(added);
			LOG(("SecretChats Error: refusing to make the secret "
				"chats "
				"openable without the passcode, because a "
				"master key could "
				"not take the OS keystore wrapper."));
			return false;
		} else if (addedWrapper) {
			added.push_back(&local);
		}
		if (local.secretChatsRequiresPasscode()) {
			secretChatsDropOsKeystoreWrappers(added);
			LOG(("SecretChats Error: refusing to make the secret "
				"chats "
				"openable without the passcode, because a "
				"master key still "
				"requires it."));
			return false;
		}
	}
	return true;
}

void Domain::secretChatsDropOsKeystoreWrappers(
		const std::vector<not_null<Account*>> &added) {
	for (const auto &account : added) {
		if (!account->secretChatsDropOsKeystoreWrapper(
				_secretChatsPasscodeSecret)) {
			LOG(("SecretChats Error: could not restore a secret "
				"chat "
				"master key after the passcode change "
				"failed."));
		}
	}
}

void RetrySecretChatMasters(not_null<Main::Domain*> owner) {
	for (const auto &entry : owner->accounts()) {
		entry.account->local().retrySecretChatMaster();
	}
}

void Domain::retrySecretChatMasters() {
	RetrySecretChatMasters(_owner);
}

void Domain::setSecretChatsPasscodeSecret(QByteArray secret) {
	SecretChats::WipeAndClear(_secretChatsPasscodeSecret);
	_secretChatsPasscodeSecret = std::move(secret);
}

} // namespace Storage
