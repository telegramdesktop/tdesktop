#include "secret_chats/secret_chats_chat_outbox.h"

#include "api/api_common.h"
#include "apiwrap.h"
#include "base/call_delayed.h"
#include "base/unixtime.h"
#include "data/data_document.h"
#include "data/data_photo.h"
#include "data/data_secret_chat.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "history/history.h"
#include "history/history_item.h"
#include "history/history_item_components.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "secret_chats/secret_chats_chat.h"
#include "secret_chats/secret_chats_chat_helpers.h"
#include "secret_chats/secret_chats_encryption.h"
#include "secret_chats/secret_chats_entities.h"
#include "secret_chats/secret_chats_instance.h"
#include "secret_chats/secret_chats_media.h"
#include "storage/details/storage_secret_chat_records.h"
#include "storage/storage_account.h"

namespace SecretChats {

bool RejectedFile(const std::optional<EnvelopeFile> &file) {
	return file && !file->id;
}

using ChatHelpers::BuildWrapper;
using ChatHelpers::RecordEntities;

void Chat::finishSent(uint64 randomId, std::optional<EnvelopeFile> file) {
	const auto op = opByRandomId(randomId);
	if (!op || op->sent) {
		return;
	}
	const auto msgId = op->msgId;
	const auto rejectedFile = RejectedFile(file);
	auto state = _state;
	auto staged = ranges::find(
		state.outbox,
		randomId,
		&OutboxOp::randomId);
	Assert(staged != end(state.outbox));
	const auto retire = rejectedFile || staged->seq < state.hisInSeqNo;
	if (retire) {
		WipeAndClear(staged->wrapper);
		state.outbox.erase(staged);
	} else {
		staged->sent = true;
		if (file) {
			staged->file = {
				.kind = OutboxFileKind::Remote,
				.id = file->id,
				.accessHash = file->accessHash,
			};
		}
	}
	auto record = std::optional<HistoryRecord>();
	const auto found = ranges::lower_bound(
		_history,
		msgId,
		ranges::less(),
		&HistoryRecord::msgId);
	const auto index = (found != end(_history)
		&& found->msgId == msgId
		&& found->randomId == randomId)
		? int(found - begin(_history))
		: -1;
	const auto rewrite = file
		&& !rejectedFile
		&& index >= 0
		&& recordAccessible(MsgId(msgId));
	if (rewrite) {
		ensurePayloadAt(index);
		if (_history[index].payloadLoaded
			&& !_history[index].payloadUnreadable) {
			record = _history[index];
			record->file = *file;
		}
	}
	const auto wipe = gsl::finally([&] {
		WipeState(state);
		if (record) {
			WipeRecord(*record);
		}
	});
	const auto committed = (!rewrite || record)
		&& session().local().secretChatTransaction([&] {
			if (rejectedFile
				&& index >= 0
				&& !_owner->removeHistoryRecords(
				id(),
				{ msgId })) {
				return false;
			}
			return (!record || writeRecord(*record, true))
				&& (retire ? outboxLogRemove(randomId)
					: outboxLogUpdate(*staged))
				&& _owner->saveState(state);
		});
	if (!committed) {
		const auto delay = std::min(
			++_sendRetries[randomId],
			30) * 1000;
		base::call_delayed(
			delay,
			[weak = base::make_weak(this), randomId,
			file] {
			if (weak) {
				weak->finishSent(randomId, file);
			}
		});
		return;
	}
	std::swap(_state, state);
	_sendRetries.remove(randomId);
	if (rejectedFile) {
		dropSendingMedia(msgId, true);
		return;
	}
	if (record) {
		std::swap(_history[index], *record);
		const auto &updated = _history[index];
		if (recordAccessible(MsgId(msgId))) {
			if (const auto media = ParseMedia(updated.mediaTl)) {
				RegisterFileSecret(
					&session(),
					file->id,
					*media,
					id(),
					{
						msgId,
						randomId
					});
			}
		}
	}
	if (const auto item = session().data().message(
		_peer->id,
		MsgId(
		msgId))) {
		item->markSent();
		if (const auto media = item->media(); file && media) {
			if (const auto photo = media->photo()) {
				photo->uploadingData = nullptr;
			} else if (const auto document = media->document()) {
				document->status = FileReady;
				document->uploadingData = nullptr;
			}
			session().data().requestItemRepaint(item);
		}
	}
}

} // namespace SecretChats
