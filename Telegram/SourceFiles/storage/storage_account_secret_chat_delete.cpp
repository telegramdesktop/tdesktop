#include "base/flat_set.h"
#include "secret_chats/secret_chats_encryption.h"
#include "secret_chats/secret_chats_store.h"
#include "storage/details/storage_secret_chat_database.h"
#include "storage/storage_account.h"

#include <QtCore/QtEndian>
#include <algorithm>

namespace Storage {

namespace {

[[nodiscard]] qint64 DeletionRowId(const details::DeletionToken &token) {
	return qFromLittleEndian<qint64>(token.data());
}

using Collection = details::SecretChatDatabase::Collection;

constexpr auto kPeerDeletionBatch = 256;
constexpr auto kMaximumDeletionRowSize = qint64(8 * 1024 * 1024);

[[nodiscard]] QByteArray EncodeDeletion(
	const details::PendingDeletion &request) {
	return details::SerializeDeletionSnapshot({
		.generation = 1,
		.operations = { request }
	});
}

[[nodiscard]] bool StorePeerDeletion(
		details::SecretChatDatabase &db,
		const details::PendingDeletion &request) {
	const auto id = DeletionRowId(request.token);
	auto value = EncodeDeletion(request);
	const auto wipeValue = gsl::finally(
		[&] { SecretChats::WipeAndClear(value); });
	auto stored = db.get(request.chatId, Collection::PeerDeletion, id);
	const auto wipeStored = gsl::finally([&] {
		if (stored) {
			SecretChats::WipeAndClear(*stored);
		}
	});
	return !value.isEmpty()
		&& stored
		&& (stored->isEmpty()
			? db.put(request.chatId, Collection::PeerDeletion, id, value)
			: details::EqualBytes(*stored, value));
}

[[nodiscard]] std::optional<qint64> StorePendingDeletion(
		details::SecretChatDatabase &db,
		const details::PendingDeletion &request) {
	auto value = EncodeDeletion(request);
	const auto wipeValue = gsl::finally(
		[&] { SecretChats::WipeAndClear(value); });
	if (value.isEmpty()) {
		return std::nullopt;
	}
	auto row = quint64(DeletionRowId(request.token));
	for (auto probe = 0; probe <= 4096; ++probe, ++row) {
		auto existing = db.get(0, Collection::PendingDeletion, qint64(row));
		const auto wipeExisting = gsl::finally([&] {
			if (existing) {
				SecretChats::WipeAndClear(*existing);
			}
		});
		if (!existing) {
			break;
		} else if (details::EqualBytes(*existing, value)) {
			return qint64(row);
		} else if (existing->isEmpty()) {
			if (db.put(0, Collection::PendingDeletion, qint64(row), value)) {
				return qint64(row);
			}
			break;
		}
		const auto other = details::ParseDeletionSnapshot(*existing);
		if (!other
			|| other->operations.size() != 1
			|| other->operations.front().token == request.token) {
			break;
		}
	}
	return std::nullopt;
}

[[nodiscard]] auto LoadDeletions(details::SecretChatDatabase &db)
-> std::optional<std::vector<SecretChatDeletionState::Operation>> {
	auto result = std::vector<SecretChatDeletionState::Operation>();
	auto corruptRows = std::vector<qint64>();
	auto targets = size_t(0);
	auto count = size_t(0);
	const auto visited = db.visitRecords(
		0,
		Collection::PendingDeletion,
		4097,
		kMaximumDeletionRowSize,
		[&](qint64 rowId, QByteArray value) {
			const auto wipeValue = gsl::finally(
				[&] { SecretChats::WipeAndClear(value); });
			if (++count > 4096) {
				corruptRows.push_back(rowId);
				return true;
			}
			auto parsed = details::ParseDeletionSnapshot(value);
			if (!parsed
				|| parsed->generation != 1
				|| parsed->operations.size() != 1) {
				corruptRows.push_back(rowId);
				return true;
			}
			auto &request = parsed->operations.front();
			const auto distance = quint64(rowId)
				- quint64(DeletionRowId(request.token));
			if (distance > 4096
				|| targets + request.targets.size() > 262144) {
				corruptRows.push_back(rowId);
				return true;
			}
			targets += request.targets.size();
			result.push_back({
				.request = std::move(request),
				.row = rowId,
				.durable = true,
			});
			return true;
		});
	const auto token = [](const auto &op) { return op.request.token; };
	ranges::sort(result, {}, token);
	auto deduped = std::vector<SecretChatDeletionState::Operation>();
	deduped.reserve(result.size());
	for (auto &op : result) {
		if (!deduped.empty() && token(deduped.back()) == token(op)) {
			corruptRows.push_back(op.row);
		} else {
			deduped.push_back(std::move(op));
		}
	}
	result = std::move(deduped);
	for (const auto corruptRow : corruptRows) {
		LOG(("SecretChats Error: corrupt pending deletion "
			"row %1.")
			.arg(corruptRow));
	}
	if (!visited || !corruptRows.empty()) {
		return std::nullopt;
	}
	return result;
}

} // namespace

bool ErasePendingDeletion(
		details::SecretChatDatabase &db,
		const SecretChatDeletionState::Operation &op) {
	auto value = db.get(0, Collection::PendingDeletion, op.row);
	const auto wipeValue = gsl::finally([&] {
		if (value) {
			SecretChats::WipeAndClear(*value);
		}
	});
	if (!value) {
		return false;
	} else if (value->isEmpty()) {
		return true;
	} else {
		auto encoded = EncodeDeletion(op.request);
		const auto wipeEncoded = gsl::finally(
			[&] { SecretChats::WipeAndClear(encoded); });
		if (details::EqualBytes(*value, encoded)) {
			return db.erase(0, Collection::PendingDeletion, op.row);
		}
	}
	const auto current = details::ParseDeletionSnapshot(*value);
	return current
		&& current->operations.size() == 1
		&& current->operations.front().token != op.request.token;
}

auto Account::pendingPeerDeletions(SecretChatId id)
-> std::optional<std::vector<details::PendingDeletion>> {
	const auto db = secretChatDatabase();
	auto result = std::vector<details::PendingDeletion>();
	auto targets = size_t(0);
	auto corruptRow = false;
	auto corruptId = qint64(0);
	auto stopped = false;
	auto corrupt = [&](qint64 rowId) {
		LOG(("SecretChats Error: corrupt peer deletion "
			"row %1.")
			.arg(rowId));
	};
	const auto visited = db
		&& db->visitRecords(
			id.bare,
			Collection::PeerDeletion,
			kPeerDeletionBatch,
			kMaximumDeletionRowSize,
			[&](qint64 rowId, QByteArray value) {
				const auto wipeValue = gsl::finally(
					[&] { SecretChats::WipeAndClear(value); });
				auto snapshot = details::ParseDeletionSnapshot(value);
				if (!snapshot
					|| snapshot->generation != 1
					|| snapshot->operations.size() != 1) {
					corruptRow = true;
					corruptId = rowId;
					return false;
				}
				auto &request = snapshot->operations.front();
				if (request.chatId != id.bare
					|| request.origin != details::DeletionOrigin::User
					|| DeletionRowId(request.token) != rowId) {
					corruptRow = true;
					corruptId = rowId;
					return false;
				}
				targets += request.targets.size();
				if (targets > 262144) {
					if (!result.empty()) {
						stopped = true;
						return false;
					}
					corruptRow = true;
					corruptId = rowId;
					return false;
				}
				result.push_back(std::move(request));
				return true;
			});
	if (corruptRow) {
		corrupt(corruptId);
		return std::nullopt;
	}
	if (!visited && !stopped) {
		return std::nullopt;
	}
	return result;
}

bool Account::consumePeerDeletion(const details::PendingDeletion &request) {
	const auto db = secretChatDatabase();
	if (!db) return false;
	const auto row = DeletionRowId(request.token);
	auto episode = db->get(request.chatId, Collection::Account, 0);
	const auto wipeEpisode = gsl::finally([&] {
		if (episode) {
			SecretChats::WipeAndClear(*episode);
		}
	});
	auto current = db->get(request.chatId, Collection::PeerDeletion, row);
	const auto wipeCurrent = gsl::finally([&] {
		if (current) {
			SecretChats::WipeAndClear(*current);
		}
	});
	auto episodeKey = QByteArray::number(request.historyFileKey);
	const auto wipeEpisodeKey = gsl::finally(
		[&] { SecretChats::WipeAndClear(episodeKey); });
	auto encoded = EncodeDeletion(request);
	const auto wipeEncoded = gsl::finally(
		[&] { SecretChats::WipeAndClear(encoded); });
	if (!episode
		|| !details::EqualBytes(*episode, episodeKey)
		|| !current
		|| current->isEmpty()) {
		return false;
	}
	if (details::EqualBytes(*current, encoded)) {
		return db->erase(request.chatId, Collection::PeerDeletion, row);
	}
	const auto snapshot = details::ParseDeletionSnapshot(*current);
	if (!snapshot
		|| snapshot->generation != 1
		|| snapshot->operations.size() != 1) {
		return false;
	}
	const auto &stored = snapshot->operations.front();
	if (stored.token != request.token
		|| stored.chatId != request.chatId
		|| stored.historyFileKey != request.historyFileKey
		|| stored.origin != request.origin
		|| stored.inbound != request.inbound
		|| request.targets.size() > stored.targets.size()
		|| !std::equal(
			request.targets.begin(),
			request.targets.end(),
			stored.targets.begin())) {
		return false;
	}
	auto remainder = stored;
	remainder.targets.erase(
		remainder.targets.begin(),
		remainder.targets.begin() + request.targets.size());
	auto remainderEncoded = EncodeDeletion(remainder);
	const auto wipeRemainderEncoded = gsl::finally(
		[&] { SecretChats::WipeAndClear(remainderEncoded); });
	return !remainderEncoded.isEmpty()
		&& db->put(
			request.chatId,
			Collection::PeerDeletion,
			row,
			remainderEncoded);
}


bool Account::loadSecretChatDeletions() {
	auto &state = _secretChatDeletions;
	if (state.load == SecretChatDeletionState::Load::Ready) {
		return true;
	}
	const auto db = secretChatDatabase();
	auto pending = db ? LoadDeletions(*db) : std::nullopt;
	if (!pending) {
		state.load = SecretChatDeletionState::Load::Unavailable;
		return false;
	}
	state.operations = std::move(*pending);
	state.load = SecretChatDeletionState::Load::Ready;
	return true;
}

bool Account::publishSecretChatDeletions(
		std::optional<details::DeletionToken> retire) {
	auto &state = _secretChatDeletions;
	if (state.publishing
		|| !loadSecretChatDeletions()
		|| !ensureSecretChatMaster()) {
		return false;
	}
	state.publishing = true;
	const auto done = gsl::finally([&] { state.publishing = false; });
	const auto db = secretChatDatabase();
	if (!db) {
		return false;
	}
	if (state.uncertain) {
		auto stored = LoadDeletions(*db);
		if (!stored) {
			return false;
		}
		std::erase_if(
			state.operations,
			[&](const auto &op) {
			return op.durable
				&& !ranges::any_of(
				*stored,
				[&](const auto &saved) {
				return saved.request.token == op.request.token;
			});
		});
		auto targetCount = size_t(0);
		for (const auto &op : state.operations) {
			targetCount += op.request.targets.size();
		}
		for (auto &saved : *stored) {
			const auto &request = saved.request;
			const auto existing = ranges::find(
				state.operations,
				request.token,
				[](const auto &op) {
					return op.request.token;
				});
			if (existing == state.operations.end()) {
				if (state.operations.size() >= 4096
					|| targetCount + request.targets.size() > 262144) {
					return false;
				}
				targetCount += request.targets.size();
				state.operations.push_back(std::move(saved));
			} else if (existing->request != request) {
				return false;
			} else {
				existing->row = saved.row;
				existing->durable = true;
			}
		}
		retire = std::nullopt;
	}
	auto count = size_t(0);
	auto targets = size_t(0);
	auto retired = (const SecretChatDeletionState::Operation*)nullptr;
	for (const auto &op : state.operations) {
		if (op.durable && (!retire || *retire != op.request.token)) {
			++count;
			targets += op.request.targets.size();
		} else if (op.durable) {
			retired = &op;
		}
	}
	auto added = std::vector<SecretChatDeletionState::Operation*>();
	if (!db->transaction([&] {
		if (retired && !ErasePendingDeletion(*db, *retired)) {
			return false;
		}
		for (auto &op : state.operations) {
			if (op.durable
				|| !op.request.historyFileKey
				|| count >= 4096
				|| op.request.targets.size() > 262144 - targets) {
				continue;
			}
			const auto row = StorePendingDeletion(*db, op.request);
			if (!row
				|| (op.notifyPeer && !StorePeerDeletion(*db, op.request))) {
				return false;
			}
			op.row = *row;
			added.push_back(&op);
			++count;
			targets += op.request.targets.size();
		}
		return true;
	})) {
		state.uncertain = true;
		return false;
	}
	state.uncertain = false;
	for (const auto op : added) {
		op->durable = true;
	}
	if (retire) {
		std::erase_if(
			state.operations,
			[&](const auto &op) {
			return op.request.token == *retire;
		});
	}
	return true;
}

DeletionResult Account::beginSecretChatDeletion(
	details::PendingDeletion request,
	bool notifyPeer,
	Fn<bool()> rewriteOutbox) {
	if (rewriteOutbox) {
		auto previous = _secretChatDeletions;
		auto result = DeletionResult();
		if (secretChatTransaction([&] {
			if (!rewriteOutbox()) {
				return false;
			}
			result = beginSecretChatDeletion(std::move(request), notifyPeer);
			return result.accepted();
		})) {
			return result;
		}
		_secretChatDeletions = std::move(previous);
		_secretChatDeletions.uncertain = true;
		return {};
	}
	if (!loadSecretChatDeletions()) {
		return {};
	}
	auto &state = _secretChatDeletions;
	for (const auto &op : state.operations) {
		if (op.request.chatId != request.chatId) {
			continue;
		}
		if (request.inbound
			&& op.request.inbound == request.inbound) {
			if (!request.targets.empty()
				&& request.targets != op.request.targets) {
				return {};
			}
			return secretChatDeletionProgress(op.request.token);
		}
		if (!request.inbound
			&& op.request.origin == request.origin
			&& op.request.targets == request.targets) {
			return secretChatDeletionProgress(op.request.token);
		}
	}
	if (request.targets.empty()) {
		return { .progress = DeletionProgress::Complete };
	}
	auto targets = request.targets.size();
	for (const auto &op : state.operations) {
		targets += op.request.targets.size();
	}
	if (state.operations.size() >= 4096 || targets > 262144) {
		return {};
	}
	const auto id = SecretChatId{ request.chatId };
	const auto db = secretChatDatabase();
	const auto kind = details::SecretChatDatabase::Collection::Account;
	if (!db
		|| !_secretChatsMap.contains(id)
		|| !db->transaction(
			[&] {
		auto existing = db->get(id.bare, kind, 0);
		const auto wipeExisting = gsl::finally([&] {
			if (existing) {
				SecretChats::WipeAndClear(*existing);
			}
		});
		if (!existing) {
			return false;
		}
		if (!existing->isEmpty()) {
			auto valid = false;
			request.historyFileKey = existing->toULongLong(
				&valid);
			return valid && request.historyFileKey;
		}
		do {
			bytes::set_random(
				bytes::object_as_span(
				&request.historyFileKey));
		} while (!request.historyFileKey);
		auto episodeKey = QByteArray::number(request.historyFileKey);
		const auto wipeEpisodeKey = gsl::finally(
			[&] { SecretChats::WipeAndClear(episodeKey); });
		return db->put(id.bare, kind, 0, episodeKey);
	})) {
		return {};
	}
	auto encoded = EncodeDeletion(request);
	const auto wipeEncoded = gsl::finally(
		[&] { SecretChats::WipeAndClear(encoded); });
	if (encoded.isEmpty()) {
		return {};
	}
	bytes::set_random(bytes::make_span(request.token));
	const auto token = request.token;
	state.operations.push_back({
		.request = std::move(request),
		.notifyPeer = notifyPeer
	});
	const auto published = publishSecretChatDeletions();
	auto result = secretChatDeletionProgress(token);
	result.advanced = published && result.accepted();
	return result;
}

DeletionResult Account::secretChatDeletionProgress(
		const details::DeletionToken &token) const {
	for (const auto &op : _secretChatDeletions.operations) {
		if (op.request.token == token) {
			return { token, op.durable
				? DeletionProgress::DurablePending
				: DeletionProgress::VolatilePending };
		}
	}
	return { token, DeletionProgress::Complete };
}

bool Account::secretChatDeletionPending() const {
	return !_secretChatDeletions.operations.empty();
}

bool Account::secretChatRecordDenied(SecretChatId id, int64 msgId) {
	if (!loadSecretChatDeletions()) {
		return true;
	}
	for (const auto &op : _secretChatDeletions.operations) {
		if (op.request.chatId == id.bare
			&& ranges::find(
				op.request.targets,
				msgId,
				&details::DeletionTarget::msgId)
					!= op.request.targets.end()) {
			return true;
		}
	}
	return false;
}

std::vector<details::DeletionTarget> Account::secretChatDeletionTargets(
		SecretChatId id,
		const std::vector<int64> &msgIds,
		const std::vector<quint64> &randomIds) const {
	auto result = std::vector<details::DeletionTarget>();
	if (msgIds.empty() && randomIds.empty()) {
		return result;
	}
	const auto wantedMsgIds = base::flat_set<int64>(
		msgIds.begin(),
		msgIds.end());
	const auto wantedRandomIds = base::flat_set<quint64>(
		randomIds.begin(),
		randomIds.end());
	for (const auto &op : _secretChatDeletions.operations) {
		if (op.request.chatId != id.bare) {
			continue;
		}
		for (const auto &target : op.request.targets) {
			if (wantedMsgIds.contains(target.msgId)
				|| wantedRandomIds.contains(target.randomId)) {
				result.push_back(target);
			}
		}
	}
	return result;
}

bool Account::removeSecretChatDeletionSlice(
		const details::PendingDeletion &request,
		size_t from,
		size_t till) {
	const auto id = SecretChatId{ request.chatId };
	const auto db = secretChatDatabase();
	using Kind = details::SecretChatDatabase::Collection;
	if (!db) {
		return false;
	}
	return db->transaction(
		[&] {
		auto episode = db->get(id.bare, Kind::Account, 0);
		const auto wipeEpisode = gsl::finally([&] {
			if (episode) {
				SecretChats::WipeAndClear(*episode);
			}
		});
		auto episodeKey = QByteArray::number(request.historyFileKey);
		const auto wipeEpisodeKey = gsl::finally(
			[&] { SecretChats::WipeAndClear(episodeKey); });
		if (!episode || !details::EqualBytes(*episode, episodeKey)) {
			return false;
		}
		auto ids = std::vector<int64>();
		for (auto index = from; index != till; ++index) {
			const auto &target = request.targets[index];
			const auto stored = db->get(
				id.bare,
				Kind::Head,
				target.msgId);
			if (!stored) {
				return false;
			}
			if (!stored->isEmpty()) {
				const auto head
					= SecretChats::DeserializeHead(
					*stored);
				if (!head
					|| head->msgId != target.msgId
					|| head->randomId
						!= target.randomId) {
					return false;
				}
			} else {
				const auto payload = db->get(
					id.bare,
					Kind::Payload,
					target.msgId);
				if (!payload || !payload->isEmpty()) {
					return false;
				}
			}
			ids.push_back(target.msgId);
		}
		return removeSecretChatHistoryRecords(id, ids);
	});
}

DeletionResult Account::retrySecretChatDeletion() {
	auto &state = _secretChatDeletions;
	if (!loadSecretChatDeletions()) {
		return {};
	}
	if (state.operations.empty()) {
		return { .progress = DeletionProgress::Complete };
	}
	const auto needsPublish = state.uncertain
		|| ranges::any_of(
		state.operations,
		[](const auto &op) { return !op.durable; });
	if (needsPublish) {
		const auto published = publishSecretChatDeletions();
		if (state.uncertain) {
			return {
				.progress = DeletionProgress::VolatilePending
			};
		}
		if (published
			&& ranges::all_of(
			state.operations,
				[](const auto &op) { return op.durable; })) {
			return {
				.progress = state.operations.empty()
				? DeletionProgress::Complete
				: DeletionProgress::DurablePending,
				.advanced = true };
		}
	}
	state.nextOperation %= state.operations.size();
	auto chosen = size_t(0);
	while (chosen < state.operations.size()
		&& !state.operations[state.nextOperation].durable) {
		state.nextOperation = (
			state.nextOperation + 1) % state.operations.size();
		++chosen;
	}
	if (chosen == state.operations.size()) {
		return { .progress = DeletionProgress::VolatilePending };
	}
	auto &op = state.operations[state.nextOperation++];
	const auto token = op.request.token;
	const auto till = std::min(
		op.nextTarget + 4096,
		op.request.targets.size());
	const auto removed = (op.nextTarget == till)
		|| removeSecretChatDeletionSlice(
			op.request,
			op.nextTarget,
			till);
	if (!removed) {
		return { token, DeletionProgress::DurablePending, false };
	}
	op.nextTarget = till;
	if (till < op.request.targets.size()) {
		return { token, DeletionProgress::DurablePending, true };
	}
	const auto retired = publishSecretChatDeletions(token);
	return { token, retired
		? DeletionProgress::Complete
		: DeletionProgress::DurablePending, retired };
}

} // namespace Storage
