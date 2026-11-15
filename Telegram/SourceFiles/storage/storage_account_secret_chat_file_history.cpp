/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "storage/storage_account_secret_chat_file_history.h"

#include "base/bytes.h"
#include "secret_chats/secret_chats_encryption.h"
#include "secret_chats/secret_chats_store.h"
#include "storage/details/storage_file_utilities.h"
#include "storage/details/storage_secret_chat_log.h"
#include "storage/details/storage_secret_chat_master.h"
#include "storage/storage_account.h"
#include "storage/storage_account_secret_chat_file_limits.h"
#include "storage/storage_encryption.h"

namespace Storage {

EncryptionKey Account::secretChatLogContainerKey(
		details::SecretChatMasterKey &master,
		const QByteArray &role) {
	const auto subkey = master.subkey("container " + role);
	auto data = bytes::vector(subkey.size());
	memcpy(data.data(), subkey.constData(), subkey.size());
	return EncryptionKey(std::move(data));
}

details::SecretChatLog *Account::secretChatLog(
		SecretChatId id,
		SecretChatKeys &keys) {
	if (!ensureSecretChatMaster()) {
		return nullptr;
	}
	auto &log = _secretChatLogs[id];
	if (!log) {
		if (!keys.historyLog) {
			keys.historyLog = details::GenerateKey(_basePath);
			writeSecretChatsIndex();
		}
		const auto role = "history:" + QByteArray::number(id.bare);
		log = std::make_unique<details::SecretChatLog>(
			_basePath + details::ToFilePart(keys.historyLog),
			secretChatLogContainerKey(*_secretChatMaster, role),
			role);
		log->setAutoCompact(false);
	}
	return log.get();
}

details::SecretChatLog *Account::secretChatOutboxLog(
		SecretChatId id,
		SecretChatKeys &keys) {
	if (!ensureSecretChatMaster()) {
		return nullptr;
	}
	auto &log = _secretChatOutboxLogs[id];
	if (!log) {
		if (!keys.outboxLog) {
			keys.outboxLog = details::GenerateKey(_basePath);
			writeSecretChatsIndex();
		}
		const auto role = "outbox:" + QByteArray::number(id.bare);
		log = std::make_unique<details::SecretChatLog>(
			_basePath + details::ToFilePart(keys.outboxLog),
			secretChatLogContainerKey(*_secretChatMaster, role),
			role);
	}
	return log.get();
}

details::SecretChatLog *Account::secretChatHeadsLog(
		SecretChatId id,
		SecretChatKeys &keys) {
	if (!ensureSecretChatMaster()) {
		return nullptr;
	}
	auto &log = _secretChatHeadsLogs[id];
	if (!log) {
		if (!keys.historyLog) {
			keys.historyLog = details::GenerateKey(_basePath);
			writeSecretChatsIndex();
		}
		const auto role = "heads:" + QByteArray::number(id.bare);
		log = std::make_unique<details::SecretChatLog>(
			_basePath
				+ details::ToFilePart(
				keys.historyLog)
				+ 'h',
			secretChatLogContainerKey(*_secretChatMaster, role),
			role);
	}
	return log.get();
}

details::SecretChatLog *Account::secretChatRecordKeysLog(
		SecretChatId id,
		SecretChatKeys &keys) {
	if (!ensureSecretChatMaster()) {
		return nullptr;
	}
	auto &log = _secretChatRecordKeysLogs[id];
	if (!log) {
		if (!keys.historyLog) {
			keys.historyLog = details::GenerateKey(_basePath);
			writeSecretChatsIndex();
		}
		const auto role = "recordkeys:" + QByteArray::number(id.bare);
		log = std::make_unique<details::SecretChatLog>(
			_basePath
				+ details::ToFilePart(
				keys.historyLog)
				+ 'k',
			secretChatLogContainerKey(*_secretChatMaster, role),
			role);
		log->setBatchSize(kSecretChatPackedBatch);
	}
	return log.get();
}

base::flat_map<int64, QByteArray> &Account::secretChatRecordKeys(
		SecretChatId id,
		SecretChatKeys &keys) {
	auto &result = _secretChatRecordKeys[id];
	if (_secretChatRecordKeysLoaded.contains(id)) {
		return result;
	}
	_secretChatRecordKeysLoaded.emplace(id);
	if (!keys.historyLog) {
		return result;
	}
	const auto path = _basePath
		+ details::ToFilePart(
		keys.historyLog)
		+ 'k';
	if (!QFile::exists(path)) {
		return result;
	}
	if (const auto log = secretChatRecordKeysLog(id, keys)) {
		for (auto &entry : log->readAllEntries()) {
			if (entry.key > 0 && entry.payload.size() == 32) {
				result.emplace(
					entry.key,
					std::move(
					entry.payload));
			}
		}
		if (log->recordCount() >= kSecretChatPackedMin
			&& (log->frameCount() * kSecretChatSparseRatio
				> log->recordCount())) {
			(void)log->compactNow(true);
		}
	}
	return result;
}

std::vector<QByteArray> Account::readSecretChatHeads(SecretChatId id) {
	const auto i = _secretChatsMap.find(id);
	if (i == _secretChatsMap.cend() || !i->second.historyLog) {
		return {};
	}
	const auto path = _basePath
		+ details::ToFilePart(i->second.historyLog)
		+ 'h';
	if (!QFile::exists(path)) {
		return {};
	}
	const auto log = secretChatHeadsLog(id, i->second);
	return log ? log->readAll() : std::vector<QByteArray>{};
}

void Account::writeSecretChatHead(
		SecretChatId id,
		int64 msgId,
		const QByteArray &head) {
	auto i = _secretChatsMap.find(id);
	if (i == _secretChatsMap.cend() || head.isEmpty()) {
		return;
	}
	const auto log = secretChatHeadsLog(id, i->second);
	if (log) {
		(void)log->write({{
			.type = details::SecretChatLogOp::Type::Append,
			.key = msgId,
			.payload = head,
		}});
	}
}

void Account::replaceSecretChatHeads(
		SecretChatId id,
		const std::vector<QByteArray> &heads) {
	auto i = _secretChatsMap.find(id);
	if (i == _secretChatsMap.cend()) {
		return;
	}
	const auto log = secretChatHeadsLog(id, i->second);
	if (!log) {
		return;
	}
	auto ops = std::vector<details::SecretChatLogOp>();
	ops.reserve(heads.size() + 1);
	ops.push_back({
		.type = details::SecretChatLogOp::Type::Clear,
		.key = 0,
		.payload = {},
	});
	for (const auto &head : heads) {
		if (head.isEmpty()) {
			continue;
		}
		auto msgId = qint64();
		auto stream = QDataStream(head);
		stream.setVersion(QDataStream::Qt_5_1);
		auto version = qint32();
		stream >> version >> msgId;
		if (stream.status() != QDataStream::Ok || !msgId) {
			continue;
		}
		ops.push_back({
			.type = details::SecretChatLogOp::Type::Append,
			.key = msgId,
			.payload = head,
		});
	}
	(void)log->write(ops);
}

auto Account::writeSecretChatHistoryPayload(
		SecretChatId id,
	int64 msgId,
	const QByteArray &payload,
	bool update)
-> std::optional<details::SecretChatLogLocation> {
	auto i = _secretChatsMap.find(id);
	if (i == _secretChatsMap.cend() || !ensureSecretChatMaster()) {
		return std::nullopt;
	}
	if (!i->second.historyLog) {
		i->second.historyLog = details::GenerateKey(_basePath);
		writeSecretChatsIndex();
	}
	auto &keys = secretChatRecordKeys(id, i->second);
	auto key = keys.find(msgId);
	auto freshKey = false;
	if (key == end(keys)) {
		auto random = bytes::vector(32);
		bytes::set_random(random);
		auto generated = QByteArray(
			reinterpret_cast<const char*>(random.data()),
			random.size());
		const auto keyLog = secretChatRecordKeysLog(id, i->second);
		if (!keyLog) {
			return std::nullopt;
		}
		const auto locations = keyLog->write({{
			.type = details::SecretChatLogOp::Type::Append,
			.key = msgId,
			.payload = generated,
		}});
		if (locations.empty() || !locations.front().valid()) {
			return std::nullopt;
		}
		key = keys.emplace(msgId, std::move(generated)).first;
		freshKey = true;
	}
	const auto sealed = SecretChats::SealRecordPayload(
		msgId,
		key->second,
		payload);
	if (sealed.isEmpty()) {
		return std::nullopt;
	}
	const auto log = secretChatLog(id, i->second);
	if (!log) {
		return std::nullopt;
	}
	const auto locations = log->write({{
		.type = (update && !freshKey)
			? details::SecretChatLogOp::Type::Update
			: details::SecretChatLogOp::Type::Append,
		.key = msgId,
		.payload = sealed,
	}});
	if (locations.empty() || !locations.front().valid()) {
		return std::nullopt;
	}
	return locations.front();
}

std::vector<QByteArray> Account::readSecretChatHistoryPayloads(
		SecretChatId id,
		const std::vector<
			std::pair<
				int64,
				details::SecretChatLogLocation>> &requests) {
	auto result = std::vector<QByteArray>();
	result.reserve(requests.size());
	auto i = _secretChatsMap.find(id);
	if (i == _secretChatsMap.cend()
		|| !i->second.historyLog
		|| !ensureSecretChatMaster()) {
		return result;
	}
	const auto path = _basePath
		+ details::ToFilePart(
		i->second.historyLog);
	if (!QFile::exists(path)) {
		return result;
	}
	const auto log = secretChatLog(id, i->second);
	if (!log) {
		return result;
	}
	const auto &keys = secretChatRecordKeys(id, i->second);
	for (const auto &[msgId, location] : requests) {
		auto raw = log->readAt(location, msgId);
		if (!raw) {
			result.push_back({});
			continue;
		}
		if (SecretChats::IsSealedRecordPayload(*raw)) {
			const auto key = keys.find(msgId);
			if (key == end(keys)) {
				result.push_back({});
				continue;
			}
			auto plain = SecretChats::OpenRecordPayload(
				msgId,
				key->second,
				*raw);
			result.push_back(
				plain ? std::move(
				*plain) : QByteArray());
		} else {
			// Legacy payloads can predate per-record keys.
			result.push_back(std::move(*raw));
		}
	}
	return result;
}

auto Account::readSecretChatHistoryEntries(SecretChatId id)
-> std::vector<Account::SecretChatHistoryEntry> {
	auto result = std::vector<SecretChatHistoryEntry>();
	auto i = _secretChatsMap.find(id);
	if (i == _secretChatsMap.cend()
		|| !i->second.historyLog
		|| !ensureSecretChatMaster()) {
		return result;
	}
	const auto path = _basePath
		+ details::ToFilePart(
		i->second.historyLog);
	if (!QFile::exists(path)) {
		return result;
	}
	const auto log = secretChatLog(id, i->second);
	if (!log) {
		return result;
	}
	const auto &keys = secretChatRecordKeys(id, i->second);
	for (auto &entry : log->readAllEntries()) {
		auto raw = std::move(entry.payload);
		const auto sealed = SecretChats::IsSealedRecordPayload(raw);
		if (sealed) {
			const auto key = keys.find(entry.key);
			if (key == end(keys)) {
				continue;
			}
			auto plain = SecretChats::OpenRecordPayload(
				entry.key,
				key->second,
				raw);
			if (!plain) {
				continue;
			}
			raw = std::move(*plain);
		}
		result.push_back({
			.msgId = entry.key,
			.payload = std::move(raw),
			.sealed = sealed,
			.location = entry.location,
		});
	}
	return result;
}

QString Account::replaySecretChatHistoryFileForTest(
		SecretChatId id,
		const QString &source) {
	auto i = _secretChatsMap.find(id);
	if (i == _secretChatsMap.cend() || !ensureSecretChatMaster()) {
		return u"no chat"_q;
	}
	if (!QFile::exists(source)) {
		return u"missing %1"_q.arg(source);
	}
	const auto role = "history:" + QByteArray::number(id.bare);
	const auto base = QDir::tempPath() + u"/tprivate_payload_replay"_q;
	const auto cleanup = [&] {
		for (const auto suffix : {
			"",
			"a",
			"at",
			"j",
			"jt",
			"i",
			"it"
		}) {
			QFile::remove(base + suffix);
		}
	};
	cleanup();
	const auto copied = [&] {
		for (const auto suffix : {
			"",
			"a",
			"at",
			"j",
			"jt",
			"i",
			"it"
		}) {
			const auto from = source + suffix;
			if (QFile::exists(from)) {
				QFile::copy(from, base + suffix);
			}
		}
		return QFile::exists(base);
	}();
	if (!copied) {
		cleanup();
		return u"could not copy"_q;
	}
	auto log = Storage::details::SecretChatLog(
		base,
		secretChatLogContainerKey(*_secretChatMaster, role),
		role);
	log.setAutoCompact(false);
	const auto started = crl::now();
	const auto entries = log.readAllEntries();
	const auto elapsed = crl::now() - started;
	const auto result = u"entries=%1 frames=%2 records=%3 ms=%4"_q
		.arg(int(entries.size()))
		.arg(log.frameCount())
		.arg(log.recordCount())
		.arg(elapsed);
	log.close();
	cleanup();
	return result;
}

void Account::removeSecretChatHistoryRecord(SecretChatId id, int64 msgId) {
	auto i = _secretChatsMap.find(id);
	if (i == _secretChatsMap.cend()) {
		return;
	}
	auto &keys = secretChatRecordKeys(id, i->second);
	if (const auto key = keys.find(msgId); key != end(keys)) {
		auto shredded = false;
		if (const auto keyLog = secretChatRecordKeysLog(
			id,
			i->second)) {
			auto written = false;
			(void)keyLog->write(
				{{
				.type = details::
					SecretChatLogOp::
					Type::
					Remove,
				.key = msgId,
				.payload = {},
			}},
				&written);
			auto compacted = false;
			(void)keyLog->compactNow(true, &compacted);
			shredded = written && compacted;
		}
		if (shredded) {
			SecretChats::WipeAndClear(key->second);
			keys.erase(key);
		} else {
			LOG(
				("SecretChats Error: could not shred removed "
					"record key %1 "
				"of chat %2.").arg(msgId).arg(id.bare));
		}
	}
	if (i->second.historyLog) {
		const auto path = _basePath
			+ details::ToFilePart(i->second.historyLog);
		if (QFile::exists(path)) {
			if (const auto log = secretChatLog(id, i->second)) {
				(void)log->write(
					{{
					.type = details::
						SecretChatLogOp::
						Type::
						Remove,
					.key = msgId,
					.payload = {},
				}});
			}
		}
		const auto headsPath = path + 'h';
		if (QFile::exists(headsPath)) {
			if (const auto heads = secretChatHeadsLog(
				id,
				i->second)) {
				(void)heads->write(
					{{
					.type = details::
						SecretChatLogOp::
						Type::
						Remove,
					.key = msgId,
					.payload = {},
				}});
			}
		}
		removeSecretChatSearchSlot(id, msgId);
	}
}

bool Account::clearSecretChatHistory(SecretChatId id) {
	auto i = _secretChatsMap.find(id);
	if (i == _secretChatsMap.cend()) {
		return true;
	}
	auto result = true;
	auto &keys = secretChatRecordKeys(id, i->second);
	auto cleared = false;
	if (const auto keyLog = secretChatRecordKeysLog(id, i->second)) {
		(void)keyLog->write(
			{{
			.type = details::SecretChatLogOp::Type::Clear,
			.key = 0,
			.payload = {},
		}},
			&cleared);
	}
	result = result && cleared;
	if (cleared) {
		for (auto &[msgId, key] : keys) {
			SecretChats::WipeAndClear(key);
		}
		keys.clear();
	} else {
		LOG(("SecretChats Error: could not clear record keys "
			"of chat %1.").arg(id.bare));
	}
	if (i->second.historyLog) {
		const auto path = _basePath
			+ details::ToFilePart(i->second.historyLog);
		if (QFile::exists(path)) {
			if (const auto log = secretChatLog(id, i->second)) {
				auto ok = false;
				(void)log->write(
					{{
					.type = details::
						SecretChatLogOp::
						Type::
						Clear,
					.key = 0,
					.payload = {},
				}},
					&ok);
				result = result && ok;
			} else {
				result = false;
			}
			if (QFile::exists(path + 'h')) {
				if (const auto heads = secretChatHeadsLog(
					id,
					i->second)) {
					auto ok = false;
					(void)heads->write(
						{{
						.type = details::
							SecretChatLogOp::
							Type::
							Clear,
						.key = 0,
						.payload = {},
					}},
						&ok);
					result = result && ok;
				} else {
					result = false;
				}
			}
		}
		clearSecretChatSearch(id);
	}
	return result;
}

bool Account::secretChatHistoryUnavailable(SecretChatId id) {
	auto i = _secretChatsMap.find(id);
	if (i == _secretChatsMap.cend() || !i->second.historyLog) {
		return false;
	}
	const auto path = _basePath
		+ details::ToFilePart(
		i->second.historyLog);
	if (!QFile::exists(path)) {
		return QFile::exists(path + 'c');
	}
	const auto log = secretChatLog(id, i->second);
	if (!log || log->detached()) {
		return true;
	}
	if (!QFile::exists(path + 'k')) {
		return false;
	}
	const auto keyLog = secretChatRecordKeysLog(id, i->second);
	return !keyLog || keyLog->detached();
}

std::vector<details::SecretChatLogEntry> Account::compactSecretChatHistory(
		SecretChatId id) {
	auto i = _secretChatsMap.find(id);
	if (i == _secretChatsMap.cend() || !i->second.historyLog) {
		return {};
	}
	const auto log = secretChatLog(id, i->second);
	return log ? log->compactNow(
	) : std::vector<details::SecretChatLogEntry>{};
}

} // namespace Storage
