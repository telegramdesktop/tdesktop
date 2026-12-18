#include "secret_chats/secret_chats_ttl.h"

#include "base/unixtime.h"
#include "data/data_secret_chat.h"
#include "data/data_session.h"
#include "history/history_item.h"
#include "main/main_session.h"
#include "secret_chats/secret_chats_chat.h"
#include "secret_chats/secret_chats_instance.h"
#include "secret_chats/secret_chats_lifetime.h"
#include "storage/storage_account.h"

namespace SecretChats {

bool RecordAlive(
		const HistoryRecord *cached,
		const base::flat_map<int64, std::weak_ptr<TimeId>> &deadlines,
		int64 msgId,
		TimeId now) {
	if (cached && ExpiredAt(cached->destroyAt, now)) {
		return false;
	}
	const auto i = deadlines.find(msgId);
	if (i != deadlines.end()) {
		if (const auto deadline = i->second.lock()) {
			return !ExpiredAt(*deadline, now);
		}
	}
	return cached != nullptr;
}

bool Chat::recordAccessible(MsgId msgId) const {
	if (hidden(msgId.bare)) {
		return false;
	}
	const auto cached = cachedHead(msgId.bare);
	const auto now = base::unixtime::now();
	return RecordAlive(cached, _previewDeadlines, msgId.bare, now);
}

void Chat::postExpiry() {
	if (_owner->_closing) {
		return;
	}
	const auto weak = base::make_weak(this);
	const auto ordered = [weak] { return weak->destroyExpiredRecords(); };
	if (!state().outbox.empty()
		|| !session().local().secretChatQueue().post(
			[=]() -> Task<> {
				if (!weak) {
					co_return;
				} else if (!weak->_state.outbox.empty()) {
					weak->post(ordered);
				} else {
					co_await weak->destroyExpiredRecords();
				}
			},
			0,
			Storage::SecretChatQueue::Kind::Maintenance)) {
		post(ordered);
	}
}

auto Chat::loadExpiredPage(TimeId now, TimeId after, int64 msgId)
-> Task<std::optional<Ttl::Deadlines>> {
	auto due = co_await session().local().expiredSecretChatMessageIds(
		id(),
		now,
		Ttl::kExpiredFetch,
		after,
		msgId);
	if (!due) {
		co_return std::nullopt;
	}
	auto ids = std::vector<qint64>();
	auto count = size_t(0);
	for (const auto &[id, deadline] : *due) {
		if (!cachedHead(id)) {
			if (blockedByDeletion(id)) {
				continue;
			}
			ids.push_back(id);
		}
		if (++count == Ttl::kExpiredBatch) {
			break;
		}
	}
	if (!ids.empty()) {
		auto page = co_await queryHeads({
			.messageIds = std::move(ids),
			.limit = int(Ttl::kExpiredBatch),
		});
		if (!page) {
			co_return std::nullopt;
		}
		for (auto &row : *page) {
			(void)cacheHead(std::move(row));
		}
	}
	co_return std::move(due);
}

Task<> Chat::destroyExpiredRecords() {
	const auto now = base::unixtime::now();
	const auto indexes = co_await _ttlScheduler.expiredIndexes(
		now,
		_history,
		[=](TimeId after, int64 msgId) {
			return loadExpiredPage(now, after, msgId);
		},
		[this](int64 id) -> Task<int> {
			if (!cachedHead(id) && blockedByDeletion(id)) {
				co_return -1;
			}
			co_return co_await ensureHead(id);
		});
	if (indexes.empty()) {
		_ttlScheduler.resetRetry();
		co_await scheduleTtlCheck();
		co_return;
	}
	auto targets = std::vector<Storage::details::DeletionTarget>();
	auto expired = std::vector<int64>();
	targets.reserve(indexes.size());
	expired.reserve(indexes.size());
	co_await ensureExpiredMediaFiles(indexes);
	for (const auto index : indexes) {
		const auto &record = _history[index];
		targets.push_back({ record.msgId, record.randomId });
		expired.push_back(record.msgId);
	}
	const auto result = co_await beginDeletion(
		Deletion::Request(
			id().bare,
			Storage::details::DeletionOrigin::Expired,
			std::move(targets)));
	if (result.accepted()) {
		const auto wasDematerializing = _dematerializing;
		const auto wasMaterializing = _materializing;
		_dematerializing = _materializing = true;
		const auto guard = gsl::finally([&] {
			_dematerializing = wasDematerializing;
			_materializing = wasMaterializing;
		});
		for (const auto index : indexes) {
			auto &record = _history[index];
			scrubRecordMedia(record);
			WipeRecordPayload(record);
			cancelPendingUpload(record.msgId);
		}
		for (const auto msgId : expired) {
			if (const auto item = session().data().message(
				_peer->id,
				MsgId(msgId))) {
				item->wipeText();
				item->destroy();
			}
		}
		invalidateSearchCache();
	}
	co_await _owner->finishDeletion(result);
	if (result.accepted()) {
		_ttlScheduler.resetRetry();
	}
	if (result.progress == Storage::DeletionProgress::Invalid) {
		_ttlScheduler.resetRetry();
		co_return;
	}
	if (!result.accepted()) {
		_ttlScheduler.refused(now);
		co_await scheduleTtlCheck();
		co_return;
	}

	compactRecords(expired);
	co_await ensurePreviewMaterialized();
	co_await applyHistoryCounts();
	if (indexes.size() == Ttl::kExpiredBatch) {
		_ttlTimer.cancel();
		crl::on_main([weak = base::make_weak(this)] {
			if (weak) {
				weak->postExpiry();
			}
		});
		co_return;
	}
	co_await scheduleTtlCheck();
}

} // namespace SecretChats
