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

bool Domain::secretChatsMayUsePasscode() const {
	for (const auto &entry : _owner->accounts()) {
		const auto &local = entry.account->local();
		if (details::SecretChatMasterKey::FileHasPasscodeWrapper(
			local.basePath())) {
			return true;
		}
	}
	return false;
}

bool Domain::hasSecretChatPasscodeDependency() const {
	for (const auto &entry : _owner->accounts()) {
		const auto &local = entry.account->local();
		if (local.selectedSecretChatsProtection() ==
			details::SecretChatMasterMode::Passcode) {
			return true;
		}
	}
	return false;
}

bool Domain::moveSecretChatsToSystem(PasscodeVerification verification) {
	const auto verified = accepts(verification);
	_verificationNonce = 0;
	if (!verified || _secretChatsPasscodeSecret.isEmpty()) {
		return false;
	}
	auto changed = std::vector<not_null<Account*>>();
	for (const auto &entry : _owner->accounts()) {
		auto &account = entry.account->local();
		if (account.selectedSecretChatsProtection() !=
			details::SecretChatMasterMode::Passcode) {
			continue;
		}
		account.retrySecretChatMaster();
		if (!account.chooseSecretChatsProtection(
			details::SecretChatMasterMode::OsKeystore)) {
			for (const auto previous : changed) {
				if (!previous->chooseSecretChatsProtection(
					details::SecretChatMasterMode::Passcode)) {
					LOG((
						"SecretChats Error: could not restore the previous "
						"protection method."));
				}
			}
			return false;
		}
		changed.push_back(&account);
	}
	_secretChatProtectionChanges.fire({});
	return true;
}

bool Domain::chooseSecretChatProtection(
		not_null<Account*> account,
		bool usePasscode,
		PasscodeVerification verification) {
	const auto verified = accepts(verification);
	_verificationNonce = 0;
	if ((hasPasscode() && !verified) || (usePasscode && !hasPasscode())) {
		return false;
	}
	account->retrySecretChatMaster();
	if (!account->chooseSecretChatsProtection(usePasscode
			? details::SecretChatMasterMode::Passcode
			: details::SecretChatMasterMode::OsKeystore)) {
		return false;
	}
	_secretChatProtectionChanges.fire({});
	return true;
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

bool Domain::secretChatsAddOsKeystoreWrappers(
		std::vector<not_null<Account*>> &added) {
	for (const auto &entry : _owner->accounts()) {
		auto &local = entry.account->local();
		if (local.selectedSecretChatsProtection() ==
			details::SecretChatMasterMode::Passcode) {
			continue;
		}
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
