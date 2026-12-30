#include "storage/storage_account_secret_chat_history.h"

#include "secret_chats/secret_chats_chat_search.h"
#include "secret_chats/secret_chats_encryption.h"
#include "secret_chats/secret_chats_search_text.h"
#include "secret_chats/secret_chats_store.h"
#include "storage/details/storage_secret_chat_database.h"
#include "storage/storage_secret_chat_store.h"

#include <QtCore/QCryptographicHash>

namespace Storage {

using Store = SecretChatStore;
namespace {

using Database = details::SecretChatDatabase;
using Collection = Database::Collection;

#ifdef TDESKTOP_EXTERNAL_TEST_HOOKS
[[nodiscard]] bool SearchInjectPoint(const char *point) {
	const auto value = qEnvironmentVariable("TDESKTOP_SEARCH_INJECT");
	return value == QLatin1String(point);
}
#else
[[nodiscard]] bool SearchInjectPoint(const char *) {
	return false;
}
#endif

} // namespace

details::SecretChatLogLocation SecretChatPayloadLocation(
		qint64 chatId,
		qint64 msgId,
		const QByteArray &sealed) {
	auto hash = QCryptographicHash(QCryptographicHash::Sha256);
	hash.addData(QByteArrayView(
		reinterpret_cast<const char*>(&chatId),
		sizeof(chatId)));
	hash.addData(QByteArrayView(
		reinterpret_cast<const char*>(&msgId),
		sizeof(msgId)));
	hash.addData(sealed);
	return {
		.offset = msgId,
		.seq = 1,
		.mac = hash.result(),
	};
}

quint64 Store::secretChatPayloadRowsRead() const {
	return _secretChatDatabase
		? _secretChatDatabase->payloadRowsRead()
		: 0;
}

quint64 Store::secretChatHeadRowsRead() const {
	return _secretChatDatabase ? _secretChatDatabase->headRowsRead() : 0;
}

auto Store::nextSecretChatDeadline(SecretChatId id, TimeId after)
-> std::optional<TimeId> {
	const auto db = secretChatDatabase();
	return db ? db->nextDeadline(id.bare, after) : std::nullopt;
}

auto Store::expiredSecretChatMessageIds(
		SecretChatId id,
		TimeId now,
		int limit,
		TimeId afterDeadline,
		int64 afterId)
-> std::optional<std::vector<std::pair<int64, TimeId>>> {
	const auto db = secretChatDatabase();
	return db ? db->expiredMessageIds(
		id.bare,
		now,
		limit,
		afterDeadline,
		afterId) : std::nullopt;
}

std::vector<int64> Store::deniedSecretChatHeadIds(
		SecretChatId id,
		int64 first,
		int64 last) {
	if (first > last) {
		return {};
	}
	auto &pending = _secretChatDeniedHidden.try_emplace(id).first->second;
	auto index = size_t(0);
	auto valid = true;
	for (const auto &op : _secretChatDeletions.operations) {
		if (op.request.chatId == id.bare) {
			valid = valid
				&& index < pending.tokens.size()
				&& pending.tokens[index] == op.request.token
				&& pending.targetCounts[index] == op.request.targets.size();
			++index;
		}
	}
	if (!valid || index != pending.tokens.size()) {
		pending = {};
		for (const auto &op : _secretChatDeletions.operations) {
			if (op.request.chatId == id.bare) {
				pending.tokens.push_back(op.request.token);
				pending.targetCounts.push_back(op.request.targets.size());
				for (const auto &target : op.request.targets) {
					pending.ids.push_back(target.msgId);
				}
			}
		}
		ranges::sort(pending.ids);
		pending.ids.erase(
			std::unique(pending.ids.begin(), end(pending.ids)),
			end(pending.ids));
	}
	const auto from = ranges::lower_bound(pending.ids, first);
	const auto till = ranges::upper_bound(pending.ids, last);
	return std::vector<int64>(from, till);
}

auto Store::querySecretChatHeads(
		SecretChatId id,
		Database::HeadQuery query) -> std::optional<
			std::vector<Database::Record>> {
	const auto db = secretChatDatabase();
	if (!db || !loadSecretChatDeletions()) {
		return std::nullopt;
	}
	const auto limit = query.limit;
	const auto denied = deniedSecretChatHeadIds(id, query.first, query.last);
	if (denied.empty()) {
		return db->historyHeads(id.bare, query);
	}
	if (limit == 0) {
		return std::vector<Database::Record>();
	}
	const auto target = size_t(limit < 0 || limit > 1024 ? 1024 : limit);
	const auto dateOrder = query.newestFirst
		&& query.orderByDate
		&& (query.filter == Database::HeadFilter::Inbound
			|| query.filter == Database::HeadFilter::Outbound);
	auto pageQuery = query;
	pageQuery.limit = 1024;
	if (!dateOrder) {
		auto result = std::vector<Database::Record>();
		result.reserve(target);
		while (result.size() < target) {
			auto page = db->historyHeads(id.bare, pageQuery);
			if (!page) {
				return std::nullopt;
			} else if (page->empty()) {
				break;
			}
			const auto rawSize = page->size();
			const auto cursor = page->back().id;
			for (auto &record : *page) {
				if (!ranges::binary_search(denied, record.id)) {
					result.push_back(std::move(record));
					if (result.size() >= target) {
						break;
					}
				}
			}
			if (rawSize < size_t(1024)) {
				break;
			} else if (query.newestFirst) {
				if (cursor <= query.first) {
					break;
				}
				pageQuery.last = cursor - 1;
			} else {
				if (cursor >= query.last) {
					break;
				}
				pageQuery.first = cursor + 1;
			}
		}
		return result;
	}
	struct Candidate {
		Database::Record record;
		TimeId date = 0;
	};
	auto best = std::vector<Candidate>();
	best.reserve(target);
	pageQuery.newestFirst = false;
	pageQuery.orderByDate = false;
	while (true) {
		auto page = db->historyHeads(id.bare, pageQuery);
		if (!page) {
			return std::nullopt;
		} else if (page->empty()) {
			break;
		}
		const auto rawSize = page->size();
		const auto cursor = page->back().id;
		for (auto &record : *page) {
			if (ranges::binary_search(denied, record.id)) {
				continue;
			}
			const auto head = SecretChats::DeserializeHead(record.value);
			if (!head) {
				continue;
			}
			const auto betterThanWorst = best.size() < target
				|| head->date > best.back().date
				|| (head->date == best.back().date
					&& record.id > best.back().record.id);
			if (!betterThanWorst) {
				continue;
			}
			auto position = size_t(0);
			while (position < best.size()
				&& (best[position].date > head->date
					|| (best[position].date == head->date
						&& best[position].record.id > record.id))) {
				++position;
			}
			best.insert(
				best.begin() + position,
				Candidate{ std::move(record), head->date });
			if (best.size() > target) {
				best.pop_back();
			}
		}
		if (rawSize < size_t(1024) || cursor >= query.last) {
			break;
		}
		pageQuery.first = cursor + 1;
	}
	auto result = std::vector<Database::Record>();
	result.reserve(best.size());
	for (auto &candidate : best) {
		result.push_back(std::move(candidate.record));
	}
	return result;
}

std::optional<int> Store::countSecretChatHeads(
		SecretChatId id,
		Database::HeadQuery query) {
	const auto db = secretChatDatabase();
	if (!db || !loadSecretChatDeletions()) {
		return std::nullopt;
	}
	const auto denied = deniedSecretChatHeadIds(id, query.first, query.last);
	if (!denied.empty() && !query.messageIds.empty()) {
		std::erase_if(query.messageIds, [&](qint64 msgId) {
			return ranges::binary_search(denied, msgId);
		});
		if (query.messageIds.empty()) {
			return 0;
		}
		return db->historyHeadCount(id.bare, query);
	}
	auto count = db->historyHeadCount(id.bare, query);
	if (!count) {
		return std::nullopt;
	}
	constexpr auto kBatch = size_t(256);
	auto left = std::span(denied);
	while (!left.empty()) {
		const auto page = left.first(std::min(left.size(), kBatch));
		left = left.subspan(page.size());
		query.messageIds.assign(page.begin(), page.end());
		const auto hidden = db->historyHeadCount(id.bare, query);
		if (!hidden || *hidden > *count) {
			return std::nullopt;
		}
		*count -= *hidden;
	}
	return count;
}

bool Store::writeSecretChatHead(
		SecretChatId id,
		int64 msgId,
		const QByteArray &head) {
	const auto db = secretChatDatabase();
	return db
		&& !head.isEmpty()
		&& !secretChatRecordDenied(id, msgId)
		&& db->put(id.bare, Collection::Head, msgId, head);
}

auto Store::writeRecord(
		SecretChatId id,
		SecretChats::HistoryRecord record,
		bool update,
		TimeId now) -> std::optional<details::SecretChatLogLocation> {
	const auto wipe = gsl::finally([&] { SecretChats::WipeRecord(record); });
	auto location = std::optional<details::SecretChatLogLocation>();
	const auto saved = secretChatTransaction([&] {
		location = writeSecretChatHistoryPayload(
			id,
			record.msgId,
			SecretChats::SerializePayload(record),
			update);
		if (!location || SearchInjectPoint("payload-slot")) {
			return false;
		}
		auto folded = SecretChats::Searchable(record, now)
			? SecretChats::Search::Fold(record.text)
			: QString();
		if (!indexSecretChatMessage(id, record.msgId, std::move(folded))
			|| SearchInjectPoint("slot-head")) {
			return false;
		}
		record.payloadLoaded = true;
		record.payloadOffset = location->offset;
		record.payloadSeq = location->seq;
		record.payloadMac = location->mac;
		return writeSecretChatHead(
			id,
			record.msgId,
			SecretChats::SerializeHead(record));
	});
	return saved ? std::move(location) : std::nullopt;
}

auto Store::writeSecretChatHistoryPayload(
		SecretChatId id,
		int64 msgId,
		QByteArray payload,
		bool update)
-> std::optional<details::SecretChatLogLocation> {
	const auto wipe = gsl::finally([&] {
		SecretChats::WipeAndClear(payload);
	});
	const auto db = secretChatDatabase();
	if (!db
		|| !currentSecretChatExists(id)
		|| secretChatRecordDenied(
		id,
		msgId)) {
		return std::nullopt;
	}
	auto sealed = QByteArray();
	const auto saved = secretChatTransaction(
		[&] {
		if (_secretChatsMap[id].key.isEmpty()) {
			backupIndex();
			if (!prepareMediaCache(id)) {
				return false;
			}
		}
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
		sealed = SecretChats::SealRecordPayload(
			id.bare,
			msgId,
			*key,
			payload);
		return !sealed.isEmpty()
			&& db->put(
			id.bare,
			Collection::Payload,
			msgId,
			sealed);
	});
	return saved ? std::make_optional(
		SecretChatPayloadLocation(id.bare, msgId, sealed)) : std::nullopt;
}

auto Store::readSecretChatHistoryPayloads(
		SecretChatId id,
		const std::vector<std::pair<int64,
		details::SecretChatLogLocation>> &requests)
			-> std::optional<std::vector<QByteArray>> {
	auto result = std::vector<QByteArray>(requests.size());
	const auto db = secretChatDatabase();
	if (!db) {
		return std::nullopt;
	}
	auto ids = std::vector<qint64>();
	auto slots = std::vector<int>();
	ids.reserve(requests.size());
	slots.reserve(requests.size());
	for (auto i = 0; i != int(requests.size()); ++i) {
		const auto &[msgId, location] = requests[i];
		if (location.offset == msgId
			&& location.seq == 1
			&& !secretChatRecordDenied(id, msgId)) {
			ids.push_back(msgId);
			slots.push_back(i);
		}
	}
	const auto read = db->readPayloadPage(
		id.bare,
		ids,
		[&](int index, QByteArray sealed, QByteArray key) {
			const auto wipe = gsl::finally([&] {
				SecretChats::WipeAndClear(key);
			});
			const auto slot = slots[index];
			const auto &[msgId, location] = requests[slot];
			if (key.size() == 32
				&& !sealed.isEmpty()
				&& SecretChatPayloadLocation(
					id.bare,
					msgId,
					sealed).mac == location.mac) {
				if (auto plain = SecretChats::OpenRecordPayload(
						id.bare,
						msgId,
						key,
						sealed)) {
					result[slot] = std::move(*plain);
				}
			}
		});
	if (!read || SearchInjectPoint("payload-read")) {
		for (auto &plain : result) {
			SecretChats::WipeAndClear(plain);
		}
		return std::nullopt;
	}
	return result;
}

bool Store::clearSecretChatHistory(SecretChatId id) {
	backupIndex();
	const auto db = secretChatDatabase();
	const auto result = db
		&& db->transaction([&] {
		return db->erase(id.bare, Collection::Account, 3)
			&& db->erase(id.bare, Collection::Account, 1)
			&& db->clear(id.bare, Collection::PendingCacheRemoval)
			&& db->clear(id.bare, Collection::PendingDeadline)
			&& db->clear(id.bare, Collection::RecordKey)
			&& db->clear(id.bare, Collection::Head)
			&& db->clear(id.bare, Collection::Payload)
			&& db->eraseIndexedMessages(id.bare);
	});
	if (result) {
		const auto i = _secretChatsMap.find(id);
		if (i != _secretChatsMap.end()) {
			SecretChats::WipeAndClear(i->second.key);
		}
	}
	return result;
}

bool Store::indexSecretChatMessage(
		SecretChatId id,
		int64 msgId,
		QString folded) {
	const auto wipe = gsl::finally([&] {
		SecretChats::WipeAndClear(folded);
	});
	const auto db = secretChatDatabase();
	return db
		&& !secretChatRecordDenied(id, msgId)
		&& db->indexMessage(id.bare, msgId, folded);
}

auto Store::searchSecretChatMessages(
		quint64 searchOwner,
		SecretChatId id,
		const std::shared_ptr<const QString> &query,
		int64 below,
		int limit,
		TimeId now,
		std::span<const int64> hidden)
-> std::optional<details::SecretChatDatabase::SearchPage> {
	const auto db = secretChatDatabase();
	if (!db || !loadSecretChatDeletions()) {
		return std::nullopt;
	}
	auto &pending = _secretChatPendingHidden.try_emplace(id).first->second;
	auto index = size_t(0);
	auto valid = true;
	for (const auto &op : _secretChatDeletions.operations) {
		if (op.request.chatId == id.bare) {
			valid = valid
				&& index < pending.tokens.size()
				&& pending.tokens[index] == op.request.token
				&& pending.targetCounts[index] == op.request.targets.size();
			++index;
		}
	}
	if (!valid || index != pending.tokens.size()) {
		pending = {};
		for (const auto &op : _secretChatDeletions.operations) {
			if (op.request.chatId == id.bare) {
				pending.tokens.push_back(op.request.token);
				pending.targetCounts.push_back(op.request.targets.size());
				for (const auto &target : op.request.targets) {
					pending.ids.push_back(target.msgId);
				}
			}
		}
	}
	_searchOwner = searchOwner;
	auto result = db->searchMessages(
		id.bare,
		query,
		below,
		limit,
		now,
		hidden,
		pending.ids,
		this);
	if (pending.tokens.empty()) {
		_secretChatPendingHidden.remove(id);
	}
	return result;
}

void Store::releaseSecretChatSearch(quint64 searchOwner) {
	if (_secretChatDatabase && _searchOwner == searchOwner) {
		_secretChatDatabase->releaseSearch(this);
		_searchOwner = 0;
	}
}

bool Store::writeSecretChatOutbox(
	SecretChatId id,
		details::SecretChatLogOp op) {
	const auto wipe = gsl::finally([&] {
		SecretChats::WipeAndClear(op.payload);
	});
	const auto db = secretChatDatabase();
	if (!db || !currentSecretChatExists(id)) {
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
		return db->transaction([&] {
			return db->clear(id.bare, Collection::PendingDeadline)
				&& db->clear(id.bare, Collection::Outbox);
		});
	default:
		return false;
	}
}

bool Store::restoreSecretChatOutbox(
		SecretChatId id,
		std::vector<SecretChats::OutboxOp> &result) {
	const auto db = secretChatDatabase();
	auto restored = std::vector<SecretChats::OutboxOp>();
	const auto restore = [&](qint64 row, QByteArray value, int size) {
		const auto compact = (size != value.size());
		auto op = compact
			? SecretChats::DeserializeOutboxMetadata(
				value,
				size - value.size())
			: SecretChats::DeserializeOutboxOp(value);
		if (compact && !op) {
			auto full = readSecretChatOutboxEntry(id, uint64(row));
			if (full) {
				op = SecretChats::DeserializeOutboxOp(*full);
				SecretChats::WipeAndClear(*full);
			}
		}
		SecretChats::WipeAndClear(value);
		if (!op || qint64(op->randomId) != row) {
			if (op) {
				SecretChats::WipeAndClear(op->wrapper);
			}
			return false;
		}
		SecretChats::WipeAndClear(op->wrapper);
		op->storedCiphertext = true;
		restored.push_back(std::move(*op));
		return true;
	};
	if (!db || !db->visitOutbox(id.bare, restore)) {
		for (auto &op : restored) {
			SecretChats::WipeAndClear(op.wrapper);
		}
		return false;
	}
	ranges::sort(restored, {}, &SecretChats::OutboxOp::seq);
	result = std::move(restored);
	return true;
}

auto Store::readSecretChatOutboxEntry(SecretChatId id, uint64 randomId)
-> std::optional<QByteArray> {
	const auto db = secretChatDatabase();
	return db
		? db->get(id.bare, Collection::Outbox, qint64(randomId))
		: std::nullopt;
}

std::vector<QByteArray> Store::readSecretChatOutbox(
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
		auto op = SecretChats::DeserializeOutboxOp(row.value);
		if (!op || qint64(op->randomId) != row.id) {
			if (op) {
				SecretChats::WipeAndClear(op->wrapper);
			}
			for (auto &value : result) {
				SecretChats::WipeAndClear(value);
			}
			for (auto &rest : *rows) {
				SecretChats::WipeAndClear(rest.value);
			}
			return {};
		}
		SecretChats::WipeAndClear(op->wrapper);
		result.push_back(std::move(row.value));
	}
	if (loaded) {
		*loaded = true;
	}
	return result;
}

bool Store::removeSecretChatHistoryRecords(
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
				Kind::PendingDeadline,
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
