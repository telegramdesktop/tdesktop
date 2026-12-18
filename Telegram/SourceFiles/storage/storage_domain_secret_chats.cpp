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

namespace {

[[nodiscard]] bool EraseStore(const QString &path) {
	const auto folder = QFileInfo(QDir(path).absolutePath());
	if (folder.isSymLink()) {
		return false;
	} else if (!folder.exists()) {
		return details::RemoveSecretChatKeystoreElement(path);
	} else if (!folder.isDir() || !QDir(path).isReadable()) {
		return false;
	}
	const auto lock = details::LockSecretChatStore(path);
	if (!lock) {
		return false;
	}
	const auto elements = details::ReadSecretChatKeystoreElements(path);
	const auto files = RemoveSecretChatStoreFiles(path);
	const auto keys = details::RemoveSecretChatKeystoreElements(
		path,
		elements);
	return files && keys;
}

} // namespace

bool RemoveSecretChatStoreFiles(const QString &path) {
	const auto dir = QDir(path);
	const auto accountFolderSafe = [&]() {
		const auto folder = QFileInfo(QDir(path).absolutePath());
		return folder.exists()
			&& folder.isDir()
			&& !folder.isSymLink();
	};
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
	return true;
}

void Domain::eraseSecretChatStores(Fn<void(bool)> done) {
	auto paths = std::vector<QString>();
	for (auto index = 0;
			index != Main::Domain::kPremiumMaxAccounts;
			++index) {
		const auto account = Main::Account(_owner, _dataName, index);
		paths.push_back(account.local().basePath());
	}
	crl::async([
		paths = std::move(paths),
		done = std::move(done),
		release = SecretChatContext::HoldExit()
	]() mutable {
		auto erased = true;
		for (const auto &path : paths) {
			if (!EraseStore(path)) {
				erased = false;
			}
		}
		crl::on_main([
			done = std::move(done),
			release = std::move(release),
			erased
		]() mutable {
			done(erased);
			release();
		});
	});
}

} // namespace Storage
