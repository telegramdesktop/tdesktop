/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "storage/storage_account_secret_chat_file_search.h"

#include "secret_chats/secret_chats_search.h"
#include "storage/details/storage_file_utilities.h"
#include "storage/details/storage_secret_chat_log.h"
#include "storage/details/storage_secret_chat_master.h"
#include "storage/storage_account.h"
#include "storage/storage_encryption.h"

namespace Storage {

details::SecretChatLog *Account::secretChatSearchLog(
		SecretChatId id,
		SecretChatKeys &keys) {
	if (!ensureSecretChatMaster()) {
		return nullptr;
	}
	auto &log = _secretChatSearchLogs[id];
	if (!log) {
		if (!keys.historyLog) {
			keys.historyLog = details::GenerateKey(_basePath);
			writeSecretChatsIndex();
		}
		const auto role = "search:" + QByteArray::number(id.bare);
		log
			= std::make_unique<details::SecretChatLog>(
			_basePath
				+ details::ToFilePart(keys.historyLog)
				+ 's',
			secretChatLogContainerKey(*_secretChatMaster, role),
			role);
		log->setDurable(false);
	}
	return log.get();
}

QString Account::secretChatSearchPath(SecretChatId id) const {
	const auto i = _secretChatsMap.find(id);
	if (i == _secretChatsMap.cend() || !i->second.historyLog) {
		return {};
	}
	return _basePath + details::ToFilePart(i->second.historyLog) + 's';
}

bool Account::writeSecretChatSearchSlot(
		SecretChatId id,
		int64 msgId,
		const QByteArray &slot) {
	auto i = _secretChatsMap.find(id);
	if (i == _secretChatsMap.cend()
		|| slot.isEmpty()
		|| !ensureSecretChatMaster()) {
		return false;
	}
	if (!i->second.historyLog) {
		i->second.historyLog = details::GenerateKey(_basePath);
		writeSecretChatsIndex();
	}
	const auto &keys = secretChatRecordKeys(id, i->second);
	const auto key = keys.find(msgId);
	if (key == end(keys)) {
		return false;
	}
	const auto sealed = SecretChats::Search::SealSlotPayload(
		msgId,
		key->second,
		slot);
	if (sealed.isEmpty()) {
		return false;
	}
	const auto log = secretChatSearchLog(id, i->second);
	if (!log) {
		return false;
	}
	const auto locations = log->write({{
		.type = details::SecretChatLogOp::Type::Append,
		.key = msgId,
		.payload = sealed,
	}});
	return !locations.empty() && locations.front().valid();
}

auto Account::readSecretChatSearchSlots(SecretChatId id)
-> std::vector<Account::SecretChatSearchSlot> {
	auto result = std::vector<SecretChatSearchSlot>();
	auto i = _secretChatsMap.find(id);
	if (i == _secretChatsMap.cend()
		|| !i->second.historyLog
		|| !ensureSecretChatMaster()) {
		return result;
	}
	const auto path = _basePath
		+ details::ToFilePart(i->second.historyLog)
		+ 's';
	if (!QFile::exists(path)) {
		return result;
	}
	const auto log = secretChatSearchLog(id, i->second);
	if (!log) {
		return result;
	}
	const auto &keys = secretChatRecordKeys(id, i->second);
	for (auto &entry : log->readAllEntries()) {
		const auto key = keys.find(entry.key);
		if (key == end(keys)) {
			continue;
		}
		auto slot = SecretChats::Search::OpenSlotPayload(
			entry.key,
			key->second,
			entry.payload);
		if (!slot) {
			continue;
		}
		result.push_back({
			.msgId = entry.key,
			.slot = std::move(*slot),
		});
	}
	return result;
}

void Account::removeSecretChatSearchSlot(SecretChatId id, int64 msgId) {
	auto i = _secretChatsMap.find(id);
	if (i == _secretChatsMap.cend() || !i->second.historyLog) {
		return;
	}
	const auto path = _basePath
		+ details::ToFilePart(i->second.historyLog)
		+ 's';
	if (!QFile::exists(path)) {
		return;
	}
	if (const auto log = secretChatSearchLog(id, i->second)) {
		(void)log->write({{
			.type = details::SecretChatLogOp::Type::Remove,
			.key = msgId,
			.payload = {},
		}});
	}
}

void Account::clearSecretChatSearch(SecretChatId id) {
	auto i = _secretChatsMap.find(id);
	if (i == _secretChatsMap.cend() || !i->second.historyLog) {
		return;
	}
	const auto path = _basePath
		+ details::ToFilePart(i->second.historyLog)
		+ 's';
	if (!QFile::exists(path)) {
		return;
	}
	if (const auto log = secretChatSearchLog(id, i->second)) {
		(void)log->write({{
			.type = details::SecretChatLogOp::Type::Clear,
			.key = 0,
			.payload = {},
		}});
	}
}

} // namespace Storage
