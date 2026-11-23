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

bool Chat::recordAccessible(MsgId msgId) const {
	const auto i = ranges::lower_bound(
		_history,
		msgId.bare,
		ranges::less(),
		&HistoryRecord::msgId);
	return i != end(_history)
		&& i->msgId == msgId.bare
		&& RecordAlive(*i)
		&& !session().local().secretChatRecordDenied(
			id(),
			msgId.bare);
}

void Chat::destroyExpiredRecords() {
	const auto now = base::unixtime::now();
	auto expired = std::vector<int64>();
	ensureExpiredMediaPayloads();
	{
		const auto wasDematerializing = _dematerializing;
		const auto wasMaterializing = _materializing;
		_dematerializing = _materializing = true;
		const auto guard = gsl::finally([&] {
			_dematerializing = wasDematerializing;
			_materializing = wasMaterializing;
		});
		for (auto &record : _history) {
			if (ExpiredAt(record.destroyAt, now)) {
				expired.push_back(record.msgId);
				scrubRecordMedia(record);
				WipeRecordPayload(record);
				forgetPendingUpload(record.msgId);
			}
		}
		std::sort(begin(expired), end(expired));
		for (const auto msgId : expired) {
			if (const auto item = session().data().message(
				_peer->id,
				MsgId(msgId))) {
				item->destroy();
			}
		}
	}
	if (expired.empty()) {
		scheduleTtlCheck();
		return;
	}
	_searchSlots.erase(
		std::remove_if(
		begin(_searchSlots),
		end(_searchSlots),
		[&](SearchSlotEntry &entry) {
			if (!std::binary_search(
				begin(expired),
				end(expired),
				entry.msgId)) {
				return false;
			}
			Search::WipeSlot(entry.slot);
			return true;
		}),
		end(_searchSlots));
	invalidateSearchCache();
	auto targets = std::vector<Storage::details::DeletionTarget>();
	for (const auto &record : _history) {
		if (ExpiredAt(record.destroyAt, now)) {
			targets.push_back({ record.msgId, record.randomId });
		}
	}
	const auto result = session().local().beginSecretChatDeletion({
		.chatId = id().bare,
		.origin = Storage::details::DeletionOrigin::Expired,
		.targets = std::move(targets),
	});
	_owner->finishDeletion(result);
	if (!result.accepted()) {
		scheduleTtlCheck();
		return;
	}

	auto keptBefore = 0;
	auto keptInside = 0;
	for (auto index = 0; index != int(_history.size()); ++index) {
		auto &record = _history[index];
		if (!ExpiredAt(record.destroyAt, now)) {
			if (index < _windowLo) {
				++keptBefore;
			} else if (index <= _windowHi && _windowLo >= 0) {
				++keptInside;
			}
		} else {
			_randomIdToMsgId.remove(record.randomId);
			WipeRecord(record);
		}
	}
	_history.erase(
		std::remove_if(
		begin(_history),
		end(_history),
		[=](const HistoryRecord &record) {
			return ExpiredAt(record.destroyAt, now);
		}),
		end(_history));
	_windowLo = keptInside ? keptBefore : -1;
	_windowHi = keptInside ? keptBefore + keptInside - 1 : -1;
	ensurePreviewMaterialized();
	applyHistoryCounts();
	scheduleTtlCheck();
}

} // namespace SecretChats
