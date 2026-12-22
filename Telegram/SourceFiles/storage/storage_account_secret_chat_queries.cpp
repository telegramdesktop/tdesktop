#include "storage/storage_account_secret_chat_queries.h"

#include "base/unixtime.h"
#include "secret_chats/secret_chats_encryption.h"
#include "secret_chats/secret_chats_store.h"
#include "storage/storage_account.h"
#include "storage/storage_secret_chat_context.h"

namespace Storage {
namespace {

using SecretChats::Task;
using Store = SecretChatStore;
using Database = details::SecretChatDatabase;

} // namespace

auto Account::readSecretChatSession(SecretChatId id)
-> Task<std::optional<std::pair<QByteArray, QByteArray>>> {
	if (!co_await ensureSecretChatStorage()) {
		co_return {};
	}
	co_return co_await secretContext().call(
		&Store::readSecretChatSession,
		id);
}

auto Account::deferredSecretMessages(
		SecretChatId id,
		int limit,
		qint64 afterId)
-> Task<std::optional<std::vector<Database::Record>>> {
	if (!co_await ensureSecretChatStorage()) {
		co_return {};
	}
	co_return co_await secretContext().call(
		&Store::deferredSecretMessages,
		id,
		limit,
		afterId);
}

Task<bool> Account::removeDeferredSecretMessages(
		SecretChatId id,
		const std::vector<std::pair<int64, uint64>> &rows) {
	if (!co_await ensureSecretChatStorage()) {
		co_return {};
	}
	co_return co_await secretContext().call(
		&Store::removeDeferredSecretMessages,
		id,
		rows);
}

Task<bool> Account::clearDeferredSecretMessages(SecretChatId id) {
	if (!co_await ensureSecretChatStorage()) {
		co_return {};
	}
	co_return co_await secretContext().call(
		&Store::clearDeferredSecretMessages,
		id);
}

Task<bool> Account::deferSecretCacheRemovals(
		SecretChatId id,
		SecretChatStore::CacheRemovals removals) {
	Expects(_secretChatTransaction);
	co_return co_await secretContext().call(
		&Store::deferCacheRemovals,
		id,
		std::move(removals));
}

auto Account::nextSecretCacheRemovals(
		SecretChatId id,
		std::vector<int64> completed)
-> Task<std::optional<SecretChatStore::CacheRemovals>> {
	if (!co_await ensureSecretChatStorage()) {
		co_return std::nullopt;
	}
	co_return co_await secretContext().call(
		&Store::nextCacheRemovals,
		id,
		std::move(completed));
}

Task<std::optional<TimeId>> Account::nextSecretChatDeadline(
		SecretChatId id,
		TimeId after) {
	if (!co_await ensureSecretChatStorage()) {
		co_return {};
	}
	co_return co_await secretContext().call(
		&Store::nextSecretChatDeadline,
		id,
		after);
}

auto Account::expiredSecretChatMessageIds(
		SecretChatId id,
		TimeId now,
		int limit,
		TimeId afterDeadline,
		int64 afterId)
-> Task<std::optional<std::vector<std::pair<int64, TimeId>>>> {
	if (!co_await ensureSecretChatStorage()) {
		co_return {};
	}
	co_return co_await secretContext().call(
		&Store::expiredSecretChatMessageIds,
		id,
		now,
		limit,
		afterDeadline,
		afterId);
}

Task<bool> Account::writeSecretChatHead(
		SecretChatId id,
		int64 msgId,
		const QByteArray &head) {
	if (!co_await ensureSecretChatStorage()) {
		co_return {};
	}
	const auto result = co_await secretContext().call(
		[](Store &store, SecretChatId id, int64 msgId, QByteArray bytes) {
			const auto ok = store.writeSecretChatHead(id, msgId, bytes);
			const auto record = ok
				? SecretChats::DeserializeHead(bytes)
				: std::nullopt;
			return std::pair(ok, record ? record->destroyAt : TimeId());
		},
		id,
		msgId,
		head);
	if (result.second) {
		const auto update = SecretChatDeadline{ id, msgId, result.second };
		if (_secretChatTransaction) {
			_pendingDeadlines.push_back(update);
		} else {
			_secretChatDeadlines.fire_copy(update);
		}
	}
	co_return result.first;
}

auto Account::readSecretChatHistoryPayloads(
		SecretChatId id,
		const std::vector<
			std::pair<
				int64,
		details::SecretChatLogLocation>> &requests)
-> Task<std::optional<std::vector<QByteArray>>> {
	if (!co_await ensureSecretChatStorage()) {
		co_return {};
	}
	co_return co_await secretContext().call(
		&Store::readSecretChatHistoryPayloads,
		id,
		requests);
}

Task<quint64> Account::secretChatPayloadRowsRead() {
	co_return co_await secretContext().call(
		&Store::secretChatPayloadRowsRead);
}

Task<quint64> Account::secretChatHeadRowsRead() {
	co_return co_await secretContext().call(&Store::secretChatHeadRowsRead);
}

auto Account::pendingPeerDeletions(SecretChatId id)
-> Task<std::optional<std::vector<details::PendingDeletion>>> {
	if (!co_await ensureSecretChatStorage()) {
		co_return {};
	}
	co_return co_await secretContext().call(&Store::pendingPeerDeletions, id);
}

Task<bool> Account::consumePeerDeletion(
		const details::PendingDeletion &request) {
	if (!co_await ensureSecretChatStorage()) {
		co_return {};
	}
	co_return co_await secretContext().call(
		&Store::consumePeerDeletion,
		request);
}

Task<bool> Account::removeSecretChatHistoryRecords(
		SecretChatId id,
		const std::vector<int64> &msgIds) {
	if (!co_await ensureSecretChatStorage()) {
		co_return {};
	}
	co_return co_await secretContext().call(
		&Store::removeSecretChatHistoryRecords,
		id,
		msgIds);
}

Task<bool> Account::indexSecretChatMessage(
		SecretChatId id,
		int64 msgId,
		const QString &folded) {
	if (!co_await ensureSecretChatStorage()) {
		co_return {};
	}
	co_return co_await secretContext().call(
		&Store::indexSecretChatMessage,
		id,
		msgId,
		folded);
}

Task<bool> Account::writeSecretChatOutbox(
		SecretChatId id,
		const details::SecretChatLogOp &op) {
	if (!co_await ensureSecretChatStorage()) {
		co_return {};
	}
	co_return co_await secretContext().call(
		&Store::writeSecretChatOutbox,
		id,
		op);
}

Task<std::optional<QByteArray>> Account::readSecretChatOutboxEntry(
		SecretChatId id, uint64 randomId) {
	if (!co_await ensureSecretChatStorage()) {
		co_return {};
	}
	co_return co_await secretContext().call(
		&Store::readSecretChatOutboxEntry,
		id,
		randomId);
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
	if (_secretChatsIndexUnreadable
		|| _secretChatDeletions.load
			!= SecretChatDeletionState::Load::Ready) {
		return true;
	}
	const auto &hidden = _secretChatDeletions.hidden;
	const auto i = hidden.find(id.bare);
	return i != hidden.end() && ranges::binary_search(i->second, msgId);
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


Task<bool> Account::loadSecretChatDeletions() {
	if (!co_await ensureSecretChatStorage()) {
		co_return false;
	}
	if (_secretChatDeletions.load != SecretChatDeletionState::Load::Ready) {
		const auto ok = co_await secretContext().call(
			&Store::loadSecretChatDeletions);
		_secretChatDeletions = co_await secretContext().call(
			&Store::deletions);
		co_return ok;
	}
	co_return true;
}

Task<DeletionResult> Account::beginSecretChatDeletion(
		details::PendingDeletion request,
		bool notifyPeer,
		Fn<Task<bool>()> rewriteOutbox) {
	if (!co_await ensureSecretChatStorage()) {
		co_return {};
	}
	if (rewriteOutbox) {
		auto result = DeletionResult();
		const auto ok = co_await secretChatTransaction([&]() -> Task<bool> {
			if (!co_await rewriteOutbox()) {
				co_return false;
			}
			result = co_await beginSecretChatDeletion(
				std::move(request),
				notifyPeer);
			co_return result.accepted();
		});
		co_return ok ? result : DeletionResult();
	}
	const auto result = co_await secretContext().call(
		&Store::beginSecretChatDeletion,
		std::move(request),
		notifyPeer);
	if (_secretChatTransaction) {
		_secretChatRefreshDeletions = true;
	} else {
		_secretChatDeletions = co_await secretContext().call(
			&Store::deletions);
	}
	co_return result;
}

Task<DeletionResult> Account::retrySecretChatDeletion() {
	if (!co_await ensureSecretChatStorage()) {
		co_return {};
	}
	const auto result = co_await secretContext().call(
		&Store::retrySecretChatDeletion);
	if (_secretChatTransaction) {
		_secretChatRefreshDeletions = true;
	} else {
		_secretChatDeletions = co_await secretContext().call(
			&Store::deletions);
	}
	co_return result;
}

Task<bool> Account::removeSecretChat(
		SecretChatId id,
		std::optional<bool> revoke) {
	const auto ready = co_await ensureSecretChatStorage();
	if (!ready || _secretChatTransaction) {
		co_return false;
	}
	if (!co_await secretContext().call(
			&Store::removeSecretChat,
			id,
			revoke)) {
		co_return false;
	}
	const auto peer = peerFromSecretChat(id);
	_draftsMap.remove(peer);
	_draftCursorsMap.remove(peer);
	_draftsNotReadMap.remove(peer);
	secretContext().forgetDraft(id, false);
	secretContext().forgetDraft(id, true);
	_secretChatsMap.remove(id);
	if (revoke) {
		_secretChatsTombstones[rawIdFromSecretChatId(id)] = *revoke;
	}
	_secretChatDeletions = co_await secretContext().call(&Store::deletions);
	co_return true;
}

Task<bool> Account::clearSecretChatHistory(SecretChatId id) {
	if (!co_await ensureSecretChatStorage()) {
		co_return false;
	}
	if (!co_await secretContext().call(
			&Store::clearSecretChatHistory,
			id)) {
		co_return false;
	}
	if (_secretChatTransaction) {
		_secretChatRefreshIndex = true;
	} else if (const auto i = _secretChatsMap.find(id)
			; i != _secretChatsMap.end()) {
		SecretChats::WipeAndClear(i->second.key);
	}
	co_return true;
}

auto Account::writeSecretChatRecord(
		SecretChatId id,
		const SecretChats::HistoryRecord &record,
		bool update) -> Task<std::optional<details::SecretChatLogLocation>> {
	if (!co_await ensureSecretChatStorage()) {
		co_return {};
	}
	const auto deadline = SecretChatDeadline{
		id,
		record.msgId,
		record.destroyAt,
	};
	auto result = co_await secretContext().call(
		&Store::writeRecord,
		id,
		record,
		update,
		base::unixtime::now());
	if (!result) {
		_secretChatRollback |= _secretChatTransaction;
		co_return {};
	}
	const auto i = _secretChatsMap.find(id);
	if (i != _secretChatsMap.end() && i->second.key.isEmpty()) {
		if (_secretChatTransaction) {
			_secretChatRefreshIndex = true;
		} else {
			_secretChatsMap[id] = co_await secretContext().call(
				&Store::chatInfo,
				id);
		}
	}
	if (deadline.deadline) {
		if (_secretChatTransaction) {
			_pendingDeadlines.push_back(deadline);
		} else {
			_secretChatDeadlines.fire_copy(deadline);
		}
	}
	co_return result;
}

auto Account::writeSecretChatHistoryPayload(
		SecretChatId id,
		int64 msgId,
		const QByteArray &payload,
		bool update) -> Task<std::optional<details::SecretChatLogLocation>> {
	if (!co_await ensureSecretChatStorage()) {
		co_return {};
	}
	const auto location = co_await secretContext().call(
		&Store::writeSecretChatHistoryPayload,
		id,
		msgId,
		payload,
		update);
	const auto i = _secretChatsMap.find(id);
	if (location && i != _secretChatsMap.end() && i->second.key.isEmpty()) {
		if (_secretChatTransaction) {
			_secretChatRefreshIndex = true;
		} else {
			_secretChatsMap[id] = co_await secretContext().call(
				&Store::chatInfo,
				id);
		}
	}
	co_return location;
}

Task<bool> Account::restoreSecretChatOutbox(
		SecretChatId id,
		std::vector<SecretChats::OutboxOp> &result) {
	if (!co_await ensureSecretChatStorage()) {
		co_return false;
	}
	auto value = co_await secretContext().call(
		[](Store &store, SecretChatId id) {
			auto ops = std::vector<SecretChats::OutboxOp>();
			const auto ok = store.restoreSecretChatOutbox(id, ops);
			return std::pair(ok, std::move(ops));
		},
		id);
	if (value.first) {
		result = std::move(value.second);
	} else {
		for (auto &op : value.second) {
			SecretChats::WipeAndClear(op.wrapper);
		}
	}
	co_return value.first;
}

auto Account::readSecretChatOutbox(SecretChatId id, bool *loaded)
-> Task<std::vector<QByteArray>> {
	if (loaded) {
		*loaded = false;
	}
	if (!co_await ensureSecretChatStorage()) {
		co_return {};
	}
	auto value = co_await secretContext().call(
		[](Store &store, SecretChatId id) {
			auto ok = false;
			auto data = store.readSecretChatOutbox(id, &ok);
			return std::pair(ok, std::move(data));
		},
		id);
	if (loaded) {
		*loaded = value.first;
	}
	co_return std::move(value.second);
}

auto Account::searchSecretChatMessages(
		quint64 searchOwner,
		SecretChatId id,
		const std::shared_ptr<const QString> &query,
		int64 below,
		int limit,
		TimeId now,
		std::span<const int64> hidden)
-> Task<std::optional<Database::SearchPage>> {
	if (!co_await ensureSecretChatStorage()) {
		co_return {};
	}
	co_return co_await secretContext().call(
		&Store::searchSecretChatMessages,
		searchOwner,
		id,
		query,
		below,
		limit,
		now,
		std::vector<int64>(hidden.begin(), hidden.end()));
}

void Account::releaseSecretChatSearch(quint64 searchOwner) {
	if (_secretContext
		&& !secretChatQueue().post([=]() -> Task<> {
		co_await secretContext().call(
			&Store::releaseSecretChatSearch,
			searchOwner);
	})) {
		LOG(("SecretChats Error: search cleanup deferred."));
	}
}

auto Account::querySecretChatHeads(
		SecretChatId id,
		Database::HeadQuery query)
-> Task<std::optional<std::vector<Database::Record>>> {
	if (!co_await ensureSecretChatStorage()) {
		co_return {};
	}
	const auto random = std::exchange(query.randomIds, {});
	co_return co_await secretContext().call(
		[](Store &store,
			SecretChatId id,
			Database::HeadQuery query,
			std::vector<quint64> ids) {
			query.randomIds = ids;
			return store.querySecretChatHeads(id, query);
		},
		id,
		query,
		std::vector<quint64>(random.begin(), random.end()));
}

auto Account::countSecretChatHeads(
		SecretChatId id,
		Database::HeadQuery query)
-> Task<std::optional<int>> {
	if (!co_await ensureSecretChatStorage()) {
		co_return {};
	}
	const auto random = std::exchange(query.randomIds, {});
	co_return co_await secretContext().call(
		[](Store &store,
			SecretChatId id,
			Database::HeadQuery query,
			std::vector<quint64> ids) {
			query.randomIds = ids;
			return store.countSecretChatHeads(id, query);
		},
		id,
		query,
		std::vector<quint64>(random.begin(), random.end()));
}

} // namespace Storage
