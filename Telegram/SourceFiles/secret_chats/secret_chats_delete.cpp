#include "secret_chats/secret_chats_delete.h"

#include "data/data_secret_chat.h"
#include "data/data_session.h"
#include "history/history_item.h"
#include "main/main_session.h"
#include "secret_chats/secret_chats_chat.h"
#include "secret_chats/secret_chats_instance.h"

namespace SecretChats {

std::vector<HistoryRecord>::iterator FindDeletionRecord(
		std::vector<HistoryRecord> &history,
		int64 msgId) {
	return ranges::find(history, msgId, &HistoryRecord::msgId);
}

void Chat::deleteMessages(const std::vector<int64> &msgIds) {
	auto randomIds = QVector<MTPlong>();
	auto removedIds = std::vector<int64>();
	for (const auto msgId : msgIds) {
		forgetPendingUpload(msgId);
		const auto i = FindDeletionRecord(_history, msgId);
		if (i == end(_history)) {
			continue;
		}
		ensurePayloadAt(int(i - begin(_history)));
		randomIds.push_back(MTP_long(i->randomId));
		_randomIdToMsgId.remove(i->randomId);
		scrubRecordMedia(*i);
		WipeRecord(*i);
		eraseRecordAt(int(i - begin(_history)));
		dropSearchSlot(msgId);
		removedIds.push_back(msgId);
	}
	if (randomIds.isEmpty()) {
		return;
	}
	invalidateSearchCache();
	if (!_owner->removeHistoryRecords(id(), removedIds)) {
		LOG(("SecretChats Error: could not remove selected records "
			"of chat %1.").arg(_state.rawId));
	}
	if (_state.state == State::Ready) {
		sendServiceAction(
			SecretApi::MTP_decryptedMessageActionDeleteMessages(
			MTP_vector<MTPlong>(randomIds)));
	}
}

void Chat::applyDeleteMessages(const QVector<MTPlong> &randomIds) {
	auto removedIds = std::vector<int64>();
	for (const auto &randomId : randomIds) {
		const auto i = ranges::find(
			_history,
			uint64(randomId.v),
			&HistoryRecord::randomId);
		if (i == end(_history)) {
			if (const auto item = itemByRandomId(randomId.v)) {
				item->destroy();
			}
			continue;
		}
		const auto msgId = i->msgId;
		forgetPendingUpload(msgId);
		ensurePayloadAt(int(i - begin(_history)));
		scrubRecordMedia(*i);
		if (const auto item = itemByRandomId(randomId.v)) {
			item->destroy();
		}
		const auto j = FindDeletionRecord(_history, msgId);
		if (j != end(_history)) {
			_randomIdToMsgId.remove(j->randomId);
			WipeRecord(*j);
			eraseRecordAt(int(j - begin(_history)));
			dropSearchSlot(msgId);
			removedIds.push_back(msgId);
		}
	}
	if (!removedIds.empty()) {
		invalidateSearchCache();
		if (!_owner->removeHistoryRecords(id(), removedIds)) {
			LOG(
				("SecretChats Error: could not remove "
					"peer-deleted records "
				"of chat %1.").arg(_state.rawId));
		}
		ensurePreviewMaterialized();
		applyHistoryCounts();
	}
}

} // namespace SecretChats
