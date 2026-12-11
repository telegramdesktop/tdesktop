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

bool RecordAlive(const HistoryRecord &record) {
	return !ExpiredAt(record.destroyAt, base::unixtime::now());
}
namespace {

constexpr auto kMaxExpiredBatch = std::size_t{ 256 };
constexpr auto kMaxExpiredFetch = int{ 1024 };

} // namespace

bool Chat::recordAccessible(MsgId msgId) const {
	if (session().local().secretChatRecordDenied(id(), msgId.bare)) {
		return false;
	}
	if (const auto cached = cachedHead(msgId.bare)) {
		return RecordAlive(*cached);
	}
	const auto record = readHead(msgId.bare);
	return record && RecordAlive(*record);
}

std::vector<int> Chat::expiredRecordIndexes(TimeId now) {
	auto result = std::vector<int>();
	auto expired = std::vector<int64>();
	const auto ids = session().local().expiredSecretChatMessageIds(
		id(),
		now,
		kMaxExpiredFetch,
		_ttlExpiredCursorDeadline,
		_ttlExpiredCursorId);
	if (ids) {
		expired.reserve(std::min(ids->size(), kMaxExpiredBatch));
		for (const auto [msgId, deadline] : *ids) {
			_ttlExpiredCursorDeadline = deadline;
			_ttlExpiredCursorId = msgId;
			const auto index = ensureHead(msgId);
			if (index >= 0
				&& _history[index].msgId == msgId
				&& ExpiredAt(_history[index].destroyAt, now)) {
				expired.push_back(msgId);
				if (expired.size() == kMaxExpiredBatch) {
					break;
				}
			}
		}
		if (ids->empty()
			|| (ids->size() < std::size_t(kMaxExpiredFetch)
				&& expired.size() < kMaxExpiredBatch)) {
			_ttlExpiredCursorDeadline = 0;
			_ttlExpiredCursorId = 0;
		}
		result.reserve(expired.size());
		for (const auto msgId : expired) {
			const auto index = ensureHead(msgId);
			if (index >= 0) {
				result.push_back(index);
			}
		}
		std::sort(begin(result), end(result));
	} else {
		_ttlExpiredCursorDeadline = 0;
		_ttlExpiredCursorId = 0;
		for (auto i = 0; i != int(_history.size()); ++i) {
			if (ExpiredAt(_history[i].destroyAt, now)) {
				result.push_back(i);
				if (result.size() == kMaxExpiredBatch) {
					break;
				}
			}
		}
	}
	return result;
}

void Chat::destroyExpiredRecords() {
	const auto now = base::unixtime::now();
	const auto indexes = expiredRecordIndexes(now);
	if (indexes.empty()) {
		_ttlRefusalRetryAt = 0;
		_ttlRefusalDelaySeconds = 0;
		scheduleTtlCheck();
		return;
	}
	auto targets = std::vector<Storage::details::DeletionTarget>();
	auto expired = std::vector<int64>();
	targets.reserve(indexes.size());
	expired.reserve(indexes.size());
	ensureExpiredMediaFiles(indexes);
	for (const auto index : indexes) {
		const auto &record = _history[index];
		targets.push_back({ record.msgId, record.randomId });
		expired.push_back(record.msgId);
	}
	const auto result = beginDeletion({
		.chatId = id().bare,
		.origin = Storage::details::DeletionOrigin::Expired,
		.targets = std::move(targets),
	}, false);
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
	_owner->finishDeletion(result);
	if (result.accepted()) {
		_ttlRefusalRetryAt = 0;
		_ttlRefusalDelaySeconds = 0;
	}
	if (result.progress == Storage::DeletionProgress::Invalid) {
		_ttlRefusalRetryAt = 0;
		_ttlRefusalDelaySeconds = 0;
		return;
	}
	if (!result.accepted()) {
		_ttlRefusalDelaySeconds = _ttlRefusalDelaySeconds
			? std::min(_ttlRefusalDelaySeconds * 2, 30)
			: 1;
		_ttlRefusalRetryAt = now + _ttlRefusalDelaySeconds;
		scheduleTtlCheck();
		return;
	}

	auto keptBefore = 0;
	auto keptInside = 0;
	auto next = begin(expired);
	auto out = 0;
	for (auto index = 0; index != int(_history.size()); ++index) {
		auto &record = _history[index];
		if (next != end(expired) && record.msgId == *next) {
			++next;
			_randomIdToMsgId.remove(record.randomId);
			WipeRecord(record);
			continue;
		}
		if (index < _windowLo) {
			++keptBefore;
		} else if (index <= _windowHi && _windowLo >= 0) {
			++keptInside;
		}
		if (out != index) {
			_history[out] = std::move(record);
		}
		++out;
	}
	_history.resize(out);
	_windowLo = keptInside ? keptBefore : -1;
	_windowHi = keptInside ? keptBefore + keptInside - 1 : -1;
	ensurePreviewMaterialized();
	applyHistoryCounts();
	if (indexes.size() == kMaxExpiredBatch) {
		_ttlTimer.cancel();
		crl::on_main([weak = base::make_weak(this)] {
			if (weak) {
				weak->destroyExpiredRecords();
			}
		});
		return;
	}
	scheduleTtlCheck();
}

} // namespace SecretChats
