#include "secret_chats/secret_chats_ttl.h"

#include "base/unixtime.h"
#include "data/data_secret_chat.h"
#include "data/data_session.h"
#include "history/history_item.h"
#include "main/main_session.h"
#include "secret_chats/secret_chats_chat.h"
#include "secret_chats/secret_chats_instance.h"

namespace SecretChats {

bool RecordAlive(const HistoryRecord &record, TimeId now) {
	return record.destroyAt <= 0 || record.destroyAt > now;
}

void Chat::destroyExpiredRecords() {
	const auto now = base::unixtime::now();
	auto expired = std::vector<int64>();
	for (auto index = 0; index != int(_history.size()); ++index) {
		auto &record = _history[index];
		if (RecordAlive(record, now)) {
			continue;
		}
		expired.push_back(record.msgId);
		const auto loaded = record.payloadLoaded;
		if (record.hasMedia) {
			ensurePayloadAt(index);
		}
		scrubRecordMedia(record);
		if (!loaded && record.hasMedia) {
			unloadPayloadAt(index);
		}
	}
	std::sort(begin(expired), end(expired));
	if (expired.empty()) {
		scheduleTtlCheck();
		return;
	} else if (!_owner->removeHistoryRecords(id(), expired)) {
		LOG(("SecretChats Error: could not remove expired records "
			"of chat %1, retrying.").arg(_state.rawId));
		scheduleTtlCheck();
		return;
	}
	{
		const auto wasDematerializing = _dematerializing;
		const auto wasMaterializing = _materializing;
		_dematerializing = _materializing = true;
		const auto guard = gsl::finally([&] {
			_dematerializing = wasDematerializing;
			_materializing = wasMaterializing;
		});
		auto keptBefore = 0;
		auto keptInside = 0;
		for (auto index = 0; index != int(_history.size()); ++index) {
			auto &record = _history[index];
			if (RecordAlive(record, now)) {
				if (index < _windowLo) {
					++keptBefore;
				} else if (index <= _windowHi
					&& _windowLo >= 0) {
					++keptInside;
				}
				continue;
			}
			forgetPendingUpload(record.msgId);
			_randomIdToMsgId.remove(record.randomId);
			WipeRecord(record);
		}
		_history.erase(
			std::remove_if(
			begin(_history),
			end(_history),
			[=](const HistoryRecord &record) {
				return record.destroyAt > 0
					&& record.destroyAt <= now;
			}),
			end(_history));
		_windowLo = keptInside ? keptBefore : -1;
		_windowHi = keptInside ? keptBefore + keptInside - 1 : -1;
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
		for (const auto msgId : expired) {
			if (const auto item = session().data().message(
				_peer->id,
				MsgId(msgId))) {
				item->destroy();
			}
		}
	}
	ensurePreviewMaterialized();
	applyHistoryCounts();
	scheduleTtlCheck();
}

} // namespace SecretChats
