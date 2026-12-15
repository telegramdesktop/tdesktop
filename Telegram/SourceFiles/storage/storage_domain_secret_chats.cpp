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
#include "storage/details/storage_secret_chat_file.h"
#include "storage/details/storage_secret_chat_keystore.h"
#include "storage/storage_account.h"
#include "storage/storage_domain.h"

#include <QtCore/QDir>
#include <functional>

namespace Storage {

bool Domain::eraseSecretChatStores() {
	for (auto index = 0;
			index != Main::Domain::kPremiumMaxAccounts;
			++index) {
		const auto account = Main::Account(_owner, _dataName, index);
		const auto path = account.local().basePath();
		const auto accountFolderSafe = [&]() {
			const auto folder = QFileInfo(QDir(path).absolutePath());
			return folder.exists()
				&& folder.isDir()
				&& !folder.isSymLink();
		};
		const auto dir = QDir(path);
		const auto folder = QFileInfo(dir.absolutePath());
		if (folder.isSymLink()) {
			return false;
		} else if (!folder.exists()) {
			if (!details::RemoveSecretChatKeystoreElement(path)) {
				return false;
			}
			continue;
		} else if (!folder.isDir() || !dir.isReadable()) {
			return false;
		}
		if (!accountFolderSafe()
			|| !details::RemoveSecretChatMasterFiles(path)) {
			return false;
		}
		if (!accountFolderSafe()) {
			return false;
		}
		const auto entries = dir.entryInfoList(
			{
				u"secret-chats.db"_q,
				u"secret-chats.db-*"_q,
				u"secret-chats.db.anchor"_q,
				u"secret-chats.db.anchor-*"_q,
				u"scmedia_*"_q,
				u"scmk*"_q,
				u"keysecret_scmk*"_q,
			},
			QDir::AllEntries | QDir::Hidden | QDir::System);
		const std::function<bool(const QString &)> removeTree = [&](
				const QString &directory) -> bool {
			const auto directoryInfo = QFileInfo(directory);
			if (directoryInfo.isSymLink()
				|| !directoryInfo.isDir()
				|| !accountFolderSafe()) {
				return false;
			}
			const auto children = QDir(directory).entryInfoList(
				QDir::AllEntries
				| QDir::Hidden
				| QDir::System
				| QDir::NoDotAndDotDot);
			for (const auto &child : children) {
				const auto childInfo = QFileInfo(child.absoluteFilePath());
				if (childInfo.isSymLink() || !accountFolderSafe()) {
					return false;
				} else if (childInfo.isDir()) {
					if (!removeTree(child.absoluteFilePath())) {
						return false;
					}
				} else if (!QFile::remove(child.absoluteFilePath())) {
					return false;
				}
			}
			return accountFolderSafe() && QDir().rmdir(directory);
		};
		for (const auto &entry : entries) {
			const auto entryInfo = QFileInfo(entry.absoluteFilePath());
			if (entryInfo.isSymLink() || !accountFolderSafe()) {
				return false;
			} else if (entryInfo.isDir()
				&& entry.fileName().startsWith(u"scmedia_"_q)) {
				if (!removeTree(entry.absoluteFilePath())) {
					return false;
				}
			} else if (!QFile::remove(entry.absoluteFilePath())) {
				return false;
			}
		}
		if (!accountFolderSafe()
			|| !details::SyncDirectoryToDisk(path + u"scmk"_q)) {
			return false;
		}
		if (!accountFolderSafe()) {
			return false;
		}
		if (!details::RemoveSecretChatKeystoreElement(path)) {
			return false;
		}
	}
	return true;
}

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
			auto restoreFailed = false;
			for (const auto previous : changed) {
				if (!previous->chooseSecretChatsProtection(
					details::SecretChatMasterMode::Passcode)) {
					restoreFailed = true;
					LOG((
						"SecretChats Error: could not restore the previous "
						"protection method."));
				}
			}
			if (restoreFailed) {
				_secretChatProtectionChanges.fire({});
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
	if (usePasscode
		&& !appLockEnabled()
		&& setAppLockEnabled(true, {}) != SetPasscodeResult::Success) {
		return false;
	}
	account->retrySecretChatMaster();
	using Mode = details::SecretChatMasterMode;
	const auto mode = usePasscode
		? Mode::Passcode
		: account->supportsSecretChatSystemProtection()
		? Mode::OsKeystore
		: Mode::LocalKey;
	if (!account->chooseSecretChatsProtection(mode)) {
		return false;
	}
	_secretChatProtectionChanges.fire({});
	return true;
}

bool Domain::secretChatsAddPasscodeWrapper(
		const QByteArray &newSecret,
		std::vector<not_null<Account*>> &passcodeAdded) {
	if (newSecret.isEmpty()) {
		return false;
	}
	for (const auto &entry : _owner->accounts()) {
		auto &local = entry.account->local();
		auto addedWrapper = false;
		if (!local.secretChatsAddPasscodeWrapper(
				_secretChatsPasscodeSecret,
				newSecret,
				addedWrapper)) {
			secretChatsDropPasscodeWrappers(passcodeAdded, newSecret);
			return false;
		} else if (addedWrapper) {
			passcodeAdded.push_back(&local);
		}
	}
	return true;
}

bool Domain::secretChatsRefreshWrappers(
		const QByteArray &secret,
		std::vector<not_null<Account*>> &added) {
	auto &refreshed = added;
	refreshed.clear();
	for (const auto &entry : _owner->accounts()) {
		auto &local = entry.account->local();
		auto droppedPasscodeWrapper = false;
		if (!local.secretChatsRefreshWrappers(
				secret,
				droppedPasscodeWrapper)) {
			if (secret.isEmpty()) {
				secretChatsRestorePasscodeWrappers(refreshed);
			}
			return false;
		}
		if (droppedPasscodeWrapper) {
			refreshed.push_back(&local);
		}
	}
	return true;
}

void Domain::secretChatsRestorePasscodeWrappers(
		std::vector<not_null<Account*>> &added) {
	auto &refreshed = added;
	for (const auto &account : refreshed) {
		auto addedWrapper = false;
		if (!account->secretChatsAddPasscodeWrapper(
				QByteArray(),
				_secretChatsPasscodeSecret,
				addedWrapper)) {
			LOG(("SecretChats Error: could not restore a secret "
				"chat "
				"master key after the passcode change "
				"failed."));
		}
	}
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

void Domain::secretChatsDropPasscodeWrappers(
		const std::vector<not_null<Account*>> &passcodeAdded,
		const QByteArray &passcodeSecret) {
	for (const auto &account : passcodeAdded) {
		if (!account->secretChatsDropPasscodeWrapper(
				_secretChatsPasscodeSecret,
				passcodeSecret)) {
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
