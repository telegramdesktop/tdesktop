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
#include "storage/storage_account_secret_chat_file_limits.h"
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
		log->setBatchSize(kSecretChatPackedBatch);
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
	const auto written = writeSecretChatSearchSlots(
		id,
		{{
		.msgId = msgId,
		.slot = slot,
	}});
	return !written.empty() && written.front();
}

std::vector<char> Account::writeSecretChatSearchSlots(
		SecretChatId id,
		const std::vector<SecretChatSearchSlot> &slots) {
	auto result = std::vector<char>(slots.size(), char(0));
	auto i = _secretChatsMap.find(id);
	if (i == _secretChatsMap.cend()
		|| slots.empty()
		|| !ensureSecretChatMaster()) {
		return result;
	}
	if (!i->second.historyLog) {
		i->second.historyLog = details::GenerateKey(_basePath);
		writeSecretChatsIndex();
	}
	const auto &keys = secretChatRecordKeys(id, i->second);
	const auto log = secretChatSearchLog(id, i->second);
	if (!log) {
		return result;
	}
	auto batch = std::vector<details::SecretChatLogBatchEntry>();
	batch.reserve(slots.size());
	auto indexes = std::vector<int>();
	indexes.reserve(slots.size());
	for (auto index = 0; index != int(slots.size()); ++index) {
		const auto &slot = slots[index];
		if (slot.slot.isEmpty()) {
			continue;
		}
		const auto key = keys.find(slot.msgId);
		if (key == end(keys)) {
			continue;
		}
		auto sealed = SecretChats::Search::SealSlotPayload(
			slot.msgId,
			key->second,
			slot.slot);
		if (sealed.isEmpty()) {
			continue;
		}
		batch.push_back(
			{
				.key = slot.msgId,
				.payload = std::move(
			sealed) });
		indexes.push_back(index);
	}
	if (batch.empty() || !log->writeBatch(batch)) {
		return result;
	}
	for (const auto index : indexes) {
		result[index] = char(1);
	}
	return result;
}

bool Account::compactSecretChatSearch(SecretChatId id) {
	auto i = _secretChatsMap.find(id);
	if (i == _secretChatsMap.cend() || !i->second.historyLog) {
		return false;
	}
	const auto path = _basePath
		+ details::ToFilePart(i->second.historyLog)
		+ 's';
	if (!QFile::exists(path) || !ensureSecretChatMaster()) {
		return false;
	}
	const auto log = secretChatSearchLog(id, i->second);
	if (!log) {
		return false;
	}
	log->setBatchSize(kSecretChatPackedBatch);
	if (log->recordCount() < kSecretChatPackedMin
		|| log->frameCount() * kSecretChatSparseRatio
			<= log->recordCount()) {
		return false;
	}
	(void)log->compactNow(true);
	return true;
}

auto Account::readSecretChatSearchEntries(
	SecretChatId id,
	SecretChatSearchLoad *load)
-> std::vector<Storage::details::SecretChatLogEntry> {
	auto result = std::vector<details::SecretChatLogEntry>();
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
	const auto keysStarted = crl::now();
	(void)secretChatRecordKeys(id, i->second);
	if (load) {
		load->keys = crl::now() - keysStarted;
	}
	const auto replayStarted = crl::now();
	result = log->readAllEntries();
	if (load) {
		load->replay = crl::now() - replayStarted;
		load->entries = int(result.size());
		load->frames = log->frameCount();
		load->records = log->recordCount();
	}
	return result;
}

int Account::openSecretChatSearchSlots(
		SecretChatId id,
		const std::vector<details::SecretChatLogEntry> &entries,
		int from,
		int count,
		std::vector<SecretChatSearchSlot> *result) {
	auto i = _secretChatsMap.find(id);
	if (i == _secretChatsMap.cend()
		|| !i->second.historyLog
		|| !ensureSecretChatMaster()) {
		return 0;
	}
	const auto &keys = secretChatRecordKeys(id, i->second);
	const auto till = std::min(from + count, int(entries.size()));
	for (auto index = from; index != till; ++index) {
		const auto &entry = entries[index];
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
		result->push_back({
			.msgId = entry.key,
			.slot = std::move(*slot),
		});
	}
	return till - from;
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
