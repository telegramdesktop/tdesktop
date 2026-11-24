#include "storage/storage_account_secret_chat_history.h"

#include "secret_chats/secret_chats_encryption.h"
#include "secret_chats/secret_chats_store.h"
#include "storage/details/storage_secret_chat_database.h"
#include "storage/storage_account.h"

#include <QtCore/QCryptographicHash>

namespace Storage {
namespace {

using Database = details::SecretChatDatabase;
using Collection = Database::Collection;

[[nodiscard]] std::optional<QByteArray> OpenPayload(
		Database &database,
		quint64 chat,
		qint64 msgId,
		const QByteArray &sealed) {
	auto key = database.get(chat, Collection::RecordKey, msgId);
	if (!key || key->size() != 32) {
		return std::nullopt;
	}
	const auto wipe = gsl::finally(
		[&] { SecretChats::WipeAndClear(
		*key); });
	return SecretChats::OpenRecordPayload(msgId, *key, sealed);
}

} // namespace

details::SecretChatLogLocation SecretChatPayloadLocation(
		qint64 msgId,
		const QByteArray &sealed) {
	return {
		.offset = msgId,
		.seq = 1,
		.mac = QCryptographicHash::hash(
			sealed,
			QCryptographicHash::Sha256),
	};
}

quint64 Account::secretChatPayloadRowsRead() const {
	return _secretChatDatabase
		? _secretChatDatabase->payloadRowsRead()
		: 0;
}

auto Account::nextSecretChatDeadline(SecretChatId id, TimeId after)
-> std::optional<TimeId> {
	const auto db = secretChatDatabase();
	return db ? db->nextDeadline(id.bare, after) : std::nullopt;
}

auto Account::expiredSecretChatMessageIds(SecretChatId id, TimeId now)
-> std::optional<std::vector<int64>> {
	const auto db = secretChatDatabase();
	return db ? db->expiredMessageIds(id.bare, now) : std::nullopt;
}

std::vector<QByteArray> Account::readSecretChatHeads(SecretChatId id) {
	auto result = std::vector<QByteArray>();
	const auto db = secretChatDatabase();
	if (const auto entries = db ? db->list(
		id.bare,
		Collection::Head) : std::nullopt) {
		result.reserve(entries->size());
		for (auto &entry : *entries) {
			if (!secretChatRecordDenied(id, entry.id)) {
				result.push_back(entry.value);
			}
		}
	}
	return result;
}

bool Account::writeSecretChatHead(
		SecretChatId id,
		int64 msgId,
		const QByteArray &head) {
	const auto db = secretChatDatabase();
	return db
		&& !head.isEmpty()
		&& !secretChatRecordDenied(id, msgId)
		&& db->put(id.bare, Collection::Head, msgId, head);
}

auto Account::writeSecretChatHistoryPayload(
		SecretChatId id,
		int64 msgId,
		const QByteArray &payload,
		bool update)
-> std::optional<details::SecretChatLogLocation> {
	const auto db = secretChatDatabase();
	if (!db
		|| !_secretChatsMap.contains(id)
		|| secretChatRecordDenied(
		id,
		msgId)) {
		return std::nullopt;
	}
	auto sealed = QByteArray();
	const auto saved = db->transaction(
		[&] {
		auto key = db->get(id.bare, Collection::RecordKey, msgId);
		if (!key) {
			return false;
		}
		const auto wipe
			= gsl::finally(
				[&] { SecretChats::WipeAndClear(
				*key); });
		if (key->isEmpty()) {
			auto previous = db->get(
				id.bare,
				Collection::Payload,
				msgId);
			if (!previous || !previous->isEmpty()) {
				return false;
			}
			key->resize(32);
			bytes::set_random(bytes::make_detached_span(*key));
			if (!db->put(
				id.bare,
				Collection::RecordKey,
				msgId,
				*key)) {
				return false;
			}
		} else if (key->size() != 32) {
			return false;
		}
		sealed = SecretChats::SealRecordPayload(msgId, *key, payload);
		return !sealed.isEmpty()
			&& db->put(
			id.bare,
			Collection::Payload,
			msgId,
			sealed);
	});
	return saved ? std::make_optional(
		SecretChatPayloadLocation(
			msgId,
			sealed)) : std::nullopt;
}

std::vector<QByteArray> Account::readSecretChatHistoryPayloads(
		SecretChatId id,
		const std::vector<std::pair<int64,
			details::SecretChatLogLocation>> &requests) {
	auto result = std::vector<QByteArray>();
	result.reserve(requests.size());
	const auto db = secretChatDatabase();
	for (const auto &[msgId, location] : requests) {
		auto plain = std::optional<QByteArray>();
		if (db && !secretChatRecordDenied(id, msgId)) {
			const auto sealed = db->get(
				id.bare,
				Collection::Payload,
				msgId);
			if (sealed
				&& !sealed->isEmpty()
				&& location.offset == msgId
				&& location.seq == 1
				&& SecretChatPayloadLocation(
					msgId,
					*sealed).mac == location.mac) {
				plain = OpenPayload(
					*db,
					id.bare,
					msgId,
					*sealed);
			}
		}
		result.push_back(plain ? std::move(*plain) : QByteArray());
	}
	return result;
}

bool Account::clearSecretChatHistory(SecretChatId id) {
	const auto db = secretChatDatabase();
	return db
		&& db->transaction([&] {
		return db->erase(id.bare, Collection::Account, 3)
			&& db->erase(id.bare, Collection::Account, 1)
			&& db->clear(id.bare, Collection::RecordKey)
			&& db->clear(id.bare, Collection::Head)
			&& db->clear(id.bare, Collection::Payload)
			&& db->eraseIndexedMessages(id.bare);
	});
}

bool Account::indexSecretChatMessage(
		SecretChatId id,
		int64 msgId,
		const QString &folded) {
	const auto db = secretChatDatabase();
	return db
		&& !secretChatRecordDenied(id, msgId)
		&& db->indexMessage(id.bare, msgId, folded);
}

auto Account::searchSecretChatMessages(SecretChatId id, const QString &folded)
-> std::optional<std::vector<int64>> {
	const auto db = secretChatDatabase();
	auto result = db ? db->searchMessages(id.bare, folded) : std::nullopt;
	if (result) {
		std::erase_if(
			*result,
			[&](int64 msgId) { return secretChatRecordDenied(id, msgId); });
	}
	return result;
}

bool Account::writeSecretChatOutbox(
	SecretChatId id,
	const details::SecretChatLogOp &op) {
	const auto db = secretChatDatabase();
	if (!db || !_secretChatsMap.contains(id)) {
		return false;
	}
	using Type = details::SecretChatLogOp::Type;
	switch (op.type) {
	case Type::Append:
	case Type::Update:
		return !op.payload.isEmpty()
			&& db->put(
			id.bare,
			Collection::Outbox,
			op.key,
			op.payload);
	case Type::Remove:
		return db->erase(id.bare, Collection::Outbox, op.key);
	case Type::Clear:
		return db->clear(id.bare, Collection::Outbox);
	default:
		return false;
	}
}

std::vector<QByteArray> Account::readSecretChatOutbox(
	SecretChatId id,
	bool *loaded) {
	if (loaded) {
		*loaded = false;
	}
	const auto db = secretChatDatabase();
	auto rows = db ? db->list(id.bare, Collection::Outbox) : std::nullopt;
	if (!rows) {
		return {};
	}
	auto result = std::vector<QByteArray>();
	result.reserve(rows->size());
	for (auto &row : *rows) {
		const auto op = SecretChats::DeserializeOutboxOp(row.value);
		if (!op || qint64(op->randomId) != row.id) {
			return {};
		}
		result.push_back(std::move(row.value));
	}
	if (loaded) {
		*loaded = true;
	}
	return result;
}

bool Account::removeSecretChatHistoryRecords(
		SecretChatId id,
		const std::vector<int64> &msgIds) {
	const auto db = secretChatDatabase();
	using Kind = details::SecretChatDatabase::Collection;
	return db
		&& db->transaction([&] {
		for (const auto msgId : msgIds) {
			if (!db->eraseIndexedMessages(id.bare, msgId)) {
				return false;
			}
			for (const auto kind : {
				Kind::RecordKey,
				Kind::Payload,
				Kind::Head
			}) {
				if (!db->erase(id.bare, kind, msgId)) {
					return false;
				}
			}
		}
		return true;
	});
}

} // namespace Storage
