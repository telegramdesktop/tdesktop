/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "storage/storage_domain_secret_chats.h"

#include "main/main_account.h"
#include "main/main_domain.h"
#include "storage/details/storage_secret_chat_file.h"
#include "storage/details/storage_secret_chat_keystore.h"
#include "storage/storage_account.h"
#include "storage/storage_domain.h"
#include "storage/storage_secret_chat_context.h"

#include <QtCore/QDir>
#include <functional>

namespace Storage {

bool RemoveSecretChatStoreFiles(const QString &path, bool keepMaster) {
	const auto dir = QDir(path);
	const auto accountFolderSafe = [&]() {
		const auto folder = QFileInfo(QDir(path).absolutePath());
		return folder.exists()
			&& folder.isDir()
			&& !folder.isSymLink();
	};
	if (!accountFolderSafe()
		|| (!keepMaster && !details::RemoveSecretChatMasterFiles(path))) {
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
			u"secret-chats.db.logoutt*"_q,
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
		if (keepMaster
			&& (entry.fileName().startsWith(u"scmk"_q)
				|| entry.fileName().startsWith(u"keysecret_scmk"_q))) {
			continue;
		}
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
	if (keepMaster) {
		return true;
	}
	const auto marker = QFileInfo(path + u"secret-chats.db.logout"_q);
	return !marker.isSymLink()
		&& (!marker.exists()
			|| (marker.isFile()
				&& accountFolderSafe()
				&& QFile::remove(marker.absoluteFilePath())
				&& details::SyncDirectoryToDisk(marker.absoluteFilePath())));
}

bool SecretChatStore::eraseLocked() {
	Expects(_secretChatWriterLock != nullptr);

	auto hasMaster = false;
	for (const auto &name : { u"scmk"_q, u"scmkb"_q, u"scmkc"_q,
			u"scmkg"_q, u"keysecret_scmk"_q }) {
		const auto info = QFileInfo(_basePath + name);
		if (info.isSymLink() || (info.exists() && !info.isFile())) {
			return false;
		}
		hasMaster |= info.exists();
	}
	const auto elements = details::ReadSecretChatKeystoreElements(_basePath);
	const auto removed = details::RemoveSecretChatKeystoreElements(
		_basePath,
		elements);
	if (!removed) {
		LOG(("SecretChats Warning: keystore cleanup incomplete."));
	}
	const auto keepMaster = !removed && hasMaster;
	return RemoveSecretChatStoreFiles(_basePath, keepMaster) && !keepMaster;
}

void Domain::eraseSecretChatStores(Fn<void(bool)> done) {
	struct State {
		int remaining = Main::Domain::kPremiumMaxAccounts;
		bool erased = true;
	};
	const auto state = std::make_shared<State>();
	for (auto index = 0;
			index != Main::Domain::kPremiumMaxAccounts;
			++index) {
		const auto account = Main::Account(_owner, _dataName, index);
		auto context = SecretChatContext(account.local().basePath());
		context.reset(true, [=](bool erased) {
			state->erased &= erased;
			if (!--state->remaining) {
				done(state->erased);
			}
		});
	}
}

} // namespace Storage
