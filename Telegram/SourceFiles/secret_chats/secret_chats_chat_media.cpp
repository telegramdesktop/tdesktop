#include "secret_chats/secret_chats_chat_media.h"

#include "api/api_common.h"
#include "apiwrap.h"
#include "base/call_delayed.h"
#include "base/unixtime.h"
#include "data/data_document.h"
#include "data/data_document_media.h"
#include "data/data_media_types.h"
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
#include "secret_chats/secret_chats_forward.h"
#include "secret_chats/secret_chats_instance.h"
#include "secret_chats/secret_chats_media.h"
#include "secret_chats/secret_chats_outbox_revoke.h"
#include "storage/storage_account.h"

namespace SecretChats {

using ChatHelpers::BuildWrapper;
using ChatHelpers::RecordEntities;

Task<std::optional<FullMsgId>> Chat::sendFile(
		uint64 fileId,
		int32 fingerprint,
		const SecretApi::MTPDecryptedMessageMedia &media,
		const TextWithEntities &caption,
		const MaterializedMedia &preview,
		uint64 groupedId,
		MsgId replyTo,
		int32 ttlOverride,
		bool silent,
		std::shared_ptr<ForwardStep> forward) {
	Expects(_state.state == State::Ready);

	const auto randomId = allocateRandomId();
	auto state = _state;
	const auto wipeState = gsl::finally([&] { WipeState(state); });
	const auto msgId = ++state.lastMsgId;
	const auto date = base::unixtime::now();
	const auto ttl = (ttlOverride > 0) ? ttlOverride : _state.ttl;
	const auto replyToRandomId = co_await replyRandomIdFor(replyTo);
	const auto entities = EntitiesToSecret(
		caption.entities,
		entityLayer());
	const auto entitiesTl = SerializeEntities(entities);
	auto record = HistoryRecord{
		.msgId = msgId,
		.randomId = randomId,
		.out = true,
		.silent = silent,
		.ttl = ttl,
		.date = date,
		.text = caption.text,
		.entitiesTl = entitiesTl,
		.mediaTl = SerializeMedia(media),
		.groupedId = groupedId,
		.replyToRandomId = replyToRandomId,
	};
	const auto saved = co_await session().local().secretChatTransaction(
		[&]() -> Task<bool> {
			if (!co_await logAppend(record)) {
				co_return false;
			}
			co_return co_await _owner->saveState(state);
		});
	if (!saved) {
		WipeRecord(record);
		co_return std::nullopt;
	}
	std::swap(_state, state);
	rememberItem(randomId, msgId);
	_history.push_back(std::move(record));
	addLocalFileItem(_history.back(), caption, preview);
	if (arrivalWindowed()) {
		registerArrivedIndex(int(_history.size()) - 1);
	}

	_pendingUploads[msgId] = {
		.randomId = randomId,
		.fileId = fileId,
		.fingerprint = fingerprint,
		.ttl = ttl,
		.silent = silent,
		.mediaTl = SerializeMedia(media),
		.entitiesTl = entitiesTl,
		.groupedId = groupedId,
		.replyToRandomId = replyToRandomId,
		.forward = std::move(forward),
	};
	co_return FullMsgId{ _peer->id, MsgId(msgId) };
}

bool Chat::prepareUpload(int64 msgId, const Api::RemoteFileInfo *info) {
	const auto i = _pendingUploads.find(msgId);
	if (i == end(_pendingUploads) || i->second.parts || i->second.failed) {
		return false;
	}
	auto &pending = i->second;
	if (info) {
		info->file.match([&](const MTPDinputFile &data) {
			pending.parts = data.vparts().v;
		}, [&](const MTPDinputFileBig &data) {
			pending.parts = data.vparts().v;
			pending.big = true;
		}, [&](const MTPDinputFileStoryDocument &) {
			LOG(("SecretChats Error: story document upload in chat %1."
				).arg(_state.rawId));
		});
	}
	pending.failed = pending.parts <= 0;
	return true;
}

void Chat::retainUpload(int64 msgId, const Api::RemoteFileInfo *info) {
	if (prepareUpload(msgId, info)) {
		_owner->scheduleChatStorageRetry(id());
	}
}

bool Chat::uploadPending(int64 msgId) const {
	const auto i = _pendingUploads.find(msgId);
	return i != end(_pendingUploads)
		&& !i->second.failed
		&& !i->second.parts;
}

void Chat::markUploadCancelled(int64 msgId) {
	if (const auto i = _pendingUploads.find(msgId)
		; i != end(_pendingUploads)) {
		i->second.cancelled = true;
		i->second.failed = true;
		i->second.parts = 0;
		_owner->scheduleChatStorageRetry(id());
	}
}

Task<> Chat::failUploadedFile(int64 msgId) {
	const auto i = _pendingUploads.find(msgId);
	if (i == end(_pendingUploads)) {
		co_return;
	}
	const auto cancelled = i->second.cancelled;
	forgetPendingUpload(msgId);
	co_await dropSendingMedia(msgId);
	if (cancelled) {
		auto &data = session().data();
		if (const auto item = data.message(_peer->id, MsgId(msgId))
			; item && item->hasFailed()) {
			const auto history = item->history();
			data.destroyMessageWithCacheCleanup(item);
			history->requestChatListMessage();
			data.sendHistoryChangeNotifications();
		}
	}
}

Task<> Chat::sendUploadedFile(int64 msgId, const Api::RemoteFileInfo &info) {
	if (!prepareUpload(msgId, &info)) {
		co_return;
	} else if (_pendingUploads[msgId].failed) {
		co_await failUploadedFile(msgId);
	} else {
		co_await enqueueUploadedFile(msgId);
	}
}

Task<bool> Chat::retryUploadedFiles() {
	auto ready = std::vector<int64>();
	for (const auto &[id, pending] : _pendingUploads) {
		if (pending.parts || pending.failed) {
			ready.push_back(id);
		}
	}
	auto advanced = false;
	for (const auto id : ready) {
		const auto i = _pendingUploads.find(id);
		if (i != end(_pendingUploads) && i->second.failed) {
			co_await failUploadedFile(id);
		} else {
			advanced |= co_await enqueueUploadedFile(id);
		}
	}
	co_return advanced;
}

Task<bool> Chat::enqueueUploadedFile(int64 msgId) {
	const auto i = _pendingUploads.find(msgId);
	if (i == end(_pendingUploads)) {
		co_return false;
	} else if (hidden(msgId)) {
		_owner->scheduleChatStorageRetry(id());
		co_return false;
	} else if (_state.state != State::Ready
		|| !recordAccessible(MsgId(msgId))) {
		forgetPendingUpload(msgId);
		co_return false;
	}
	const auto &pending = i->second;
	const auto media = ParseMedia(pending.mediaTl);
	if (!media) {
		LOG(("SecretChats Error: lost media for upload in chat %1."
			).arg(_state.rawId));
		co_await failUploadedFile(msgId);
		co_return false;
	}
	const auto entities = ParseEntities(pending.entitiesTl);
	using Flag = SecretApi::MTPDdecryptedMessage::Flag;
	const auto message = SecretApi::MTP_decryptedMessage(
		MTP_flags(Flag::f_media
			| (pending.silent ? Flag::f_silent : Flag(0))
			| (entities.isEmpty() ? Flag(0) : Flag::f_entities)
			| (pending.groupedId ? Flag::f_grouped_id : Flag(0))
			| (pending.replyToRandomId
				? Flag::f_reply_to_random_id
				: Flag(0))),
		MTP_long(pending.randomId),
		MTP_int(pending.ttl),
		MTP_string(),
		*media,
		MTP_vector<SecretApi::MTPMessageEntity>(entities),
		MTPstring(),
		MTP_long(pending.replyToRandomId),
		MTP_long(pending.groupedId));
	const auto enqueue = [&, randomId = pending.randomId]() -> Task<bool> {
		const auto current = _pendingUploads.find(msgId);
		if (current == end(_pendingUploads)
			|| current->second.randomId != randomId
			|| !current->second.parts
			|| _state.state != State::Ready
			|| !recordAccessible(MsgId(msgId))) {
			co_return false;
		}
		const auto &pending = current->second;
		const auto seq = _state.outSeqNo;
		auto wrapper = BuildWrapper(_state, message);
		co_return co_await enqueueAndSend({
			.seq = seq,
			.randomId = pending.randomId,
			.msgId = msgId,
			.silent = pending.silent,
			.wrapper = std::move(wrapper),
			.file = {
				.kind = OutboxFileKind::Uploaded,
				.id = pending.fileId,
				.parts = pending.parts,
				.fingerprint = pending.fingerprint,
				.big = pending.big,
			},
		});
	};
	auto retryable = false;
	if (co_await commitProtocolState(enqueue, &retryable)) {
		if (const auto j = _pendingUploads.find(msgId);
				j != end(_pendingUploads) && j->second.forward) {
			j->second.forward->accepted = true;
		}
		forgetPendingUpload(msgId);
		co_return true;
	} else if (retryable || hidden(msgId)) {
		_owner->scheduleChatStorageRetry(id());
	} else {
		co_await failUploadedFile(msgId);
	}
	co_return false;
}

Task<> Chat::dropSendingMedia(int64 msgId, bool storageRemoved) {
	const auto index = co_await ensureHead(msgId);
	if (const auto item = session().data().message(
		_peer->id,
		MsgId(
		msgId))) {
		if (item->isSending()) {
			item->sendFailed();
		}
	}
	if (index >= 0) {
		co_await ensurePayloadAt(index);
	}
	if (!storageRemoved) {
		if (!co_await _owner->removeHistoryRecords(id(), { msgId })) {
			_pendingRecordRemovals.emplace(msgId);
			_owner->scheduleChatStorageRetry(id());
			co_return;
		}
	}
	if (index >= 0) {
		auto &record = _history[index];
		_previewDeadlines.remove(record.msgId);
		_randomIdToMsgId.remove(record.randomId);
		scrubRecordMedia(record);
		WipeRecord(record);
		eraseRecordAt(index);
	}
	invalidateSearchCache();
}

Task<> Chat::rememberVerifiedSticker(
		Storage::details::DeletionTarget target,
		not_null<DocumentData*> document,
		const QString &shortName) {
	const auto index = co_await ensureHead(target.msgId);
	if (index < 0 || _history[index].randomId != target.randomId
		|| !recordAccessible(MsgId(target.msgId))) {
		co_return;
	}
	co_await ensurePayloadAt(index);
	auto &record = _history[index];
	if (record.externalStickerVerified || record.payloadUnreadable) {
		co_return;
	}
	if (const auto media = BuildExternalDocument(document, shortName)) {
		auto updated = record;
		updated.mediaTl = SerializeMedia(*media, document->fileReference());
		updated.externalStickerVerified = true;
		if (co_await writeRecord(updated, true)) {
			record = std::move(updated);
		}
	}
}

std::vector<MsgId> Chat::localMusicIds() const {
	auto result = std::vector<MsgId>();
	// Use only materialized songs, in local history order. Advancing the
	// player must never start a download or a self-destruct timer.
	for (const auto &record : _history) {
		if (record.ttl
			|| record.destroyAt
			|| record.sendFailed
			|| record.fileMissing
			|| !record.payloadLoaded) {
			continue;
		}
		const auto id = MsgId(record.msgId);
		const auto item = session().data().message(_peer->id, id);
		if (!item || item->isSending() || item->hasFailed()) {
			continue;
		}
		const auto media = item->media();
		const auto document = media ? media->document() : nullptr;
		if (document
			&& document->isAudioFile()
			&& !media->ttlSeconds()
			&& mediaOpenAllowed(id)) {
			const auto view = document->createMediaView();
			if (view->loaded() && view->canBePlayed()) {
				result.push_back(id);
			}
		}
	}
	return result;
}

HistoryItem *Chat::createMaterializedMediaItem(const HistoryRecord &record) {
	const auto materialized = MaterializeMedia(&session(), record, id());
	if (!materialized) {
		LOG(
			("SecretChats Error: could not materialize media %1 "
				"in chat %2."
			).arg(
				record.msgId
			).arg(_state.rawId));
	}
	const auto replyTo = recordReplyTo(record);
	auto fields = HistoryItemCommonFields{
		.id = MsgId(record.msgId),
		.flags = MessageFlag::Local
			| OutboxSendStatus(_state, record)
			| MessageFlag::HasFromId
			| (record.silent ? MessageFlag::Silent : MessageFlag())
			| (replyTo
				? MessageFlag::HasReplyInfo
				: MessageFlag())
			| (record.out
				? MessageFlags(MessageFlag::Outgoing)
				: MessageFlags(record.unread
					? MessageFlag::ClientSideUnread
					: MessageFlag())),
		.from = record.out ? session().userPeerId() : user()->id,
		.replyTo = replyTo,
		.date = record.date,
		.viaBotName = record.viaBotName,
		.groupedId = record.groupedId,
		.mediaSpoiler = Ttl::Covered(record),
	};
	const auto history = this->history();
	const auto captionText = !record.text.isEmpty()
		? (record.out ? record.text : BoundedMediaCaption(record.text))
		: materialized
		? materialized->caption
		: QString();
	const auto caption = TextWithEntities{
		captionText,
		RecordEntities(&session(), record, captionText),
	};
	if (materialized && materialized->location) {
		return history->makeMessage(
			std::move(fields),
			caption,
			*materialized->location).get();
	}
	const auto missing = !materialized
		|| (!materialized->document && !materialized->photo);
	return missing
		? history->makeMessage(
			std::move(fields),
			caption,
			MTP_messageMediaUnsupported()).get()
		: materialized->photo
		? history->makeMessage(
			std::move(fields),
			not_null<PhotoData*>(materialized->photo),
			caption).get()
		: history->makeMessage(
			std::move(fields),
			not_null<DocumentData*>(materialized->document),
			caption).get();
}

} // namespace SecretChats
