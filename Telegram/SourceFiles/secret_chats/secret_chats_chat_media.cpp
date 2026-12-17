#include "secret_chats/secret_chats_chat_media.h"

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
#include "secret_chats/secret_chats_outbox_revoke.h"
#include "storage/storage_account.h"

namespace SecretChats {

using ChatHelpers::BuildWrapper;
using ChatHelpers::RecordEntities;

std::optional<FullMsgId> Chat::sendFile(
		uint64 fileId,
		int32 fingerprint,
		const SecretApi::MTPDecryptedMessageMedia &media,
		const TextWithEntities &caption,
		const MaterializedMedia &preview,
		uint64 groupedId,
		MsgId replyTo,
		int32 ttlOverride) {
	Expects(_state.state == State::Ready);

	const auto randomId = allocateRandomId();
	const auto msgId = ++_state.lastMsgId;
	const auto date = base::unixtime::now();
	const auto ttl = (ttlOverride > 0) ? ttlOverride : _state.ttl;
	const auto replyToRandomId = replyRandomIdFor(replyTo);
	const auto entities = EntitiesToSecret(
		caption.entities,
		entityLayer());
	const auto entitiesTl = SerializeEntities(entities);
	auto record = HistoryRecord{
		.msgId = msgId,
		.randomId = randomId,
		.out = true,
		.ttl = ttl,
		.date = date,
		.text = caption.text,
		.entitiesTl = entitiesTl,
		.mediaTl = SerializeMedia(media),
		.groupedId = groupedId,
		.replyToRandomId = replyToRandomId,
	};
	if (!logAppend(record)) {
		WipeRecord(record);
		--_state.lastMsgId;
		return std::nullopt;
	}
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
		.mediaTl = SerializeMedia(media),
		.entitiesTl = entitiesTl,
		.groupedId = groupedId,
		.replyToRandomId = replyToRandomId,
	};
	return FullMsgId{ _peer->id, MsgId(msgId) };
}

void Chat::sendUploadedFile(int64 msgId, const Api::RemoteFileInfo &info) {
	const auto i = _pendingUploads.find(msgId);
	if (i == end(_pendingUploads) || i->second.parts) {
		return;
	}
	auto &pending = i->second;
	info.file.match([&](const MTPDinputFile &data) {
		pending.parts = data.vparts().v;
	}, [&](const MTPDinputFileBig &data) {
		pending.parts = data.vparts().v;
		pending.big = true;
	}, [&](const MTPDinputFileStoryDocument &) {
		LOG(("SecretChats Error: story document upload in chat %1."
			).arg(_state.rawId));
	});
	if (pending.parts > 0) {
		enqueueUploadedFile(msgId);
	} else {
		failUploadedFile(msgId);
	}
}

bool Chat::retryUploadedFiles() {
	auto ready = std::vector<int64>();
	for (const auto &[id, pending] : _pendingUploads) {
		if (pending.parts) {
			ready.push_back(id);
		}
	}
	auto advanced = false;
	for (const auto id : ready) {
		advanced |= enqueueUploadedFile(id);
	}
	return advanced;
}

bool Chat::enqueueUploadedFile(int64 msgId) {
	const auto i = _pendingUploads.find(msgId);
	if (i == end(_pendingUploads)) {
		return false;
	} else if (_state.state != State::Ready
		|| !recordAccessible(MsgId(msgId))) {
		forgetPendingUpload(msgId);
		return false;
	}
	const auto &pending = i->second;
	const auto media = ParseMedia(pending.mediaTl);
	if (!media) {
		LOG(("SecretChats Error: lost media for upload in chat %1."
			).arg(_state.rawId));
		failUploadedFile(msgId);
		return false;
	}
	const auto entities = ParseEntities(pending.entitiesTl);
	using Flag = SecretApi::MTPDdecryptedMessage::Flag;
	const auto message = SecretApi::MTP_decryptedMessage(
		MTP_flags(Flag::f_media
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
	const auto enqueue = [&] {
		const auto seq = _state.outSeqNo;
		auto wrapper = BuildWrapper(_state, message);
		return enqueueAndSend({
			.seq = seq,
			.randomId = pending.randomId,
			.msgId = msgId,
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
	if (commitProtocolState(enqueue, &retryable)) {
		forgetPendingUpload(msgId);
		return true;
	} else if (retryable) {
		_owner->scheduleChatStorageRetry(id());
	} else {
		failUploadedFile(msgId);
	}
	return false;
}

void Chat::applySentFile(
		uint64 randomId,
		TimeId date,
		const MTPEncryptedFile &file) {
	if (file.type() == mtpc_encryptedFileEmpty) {
		finishSent(randomId, EnvelopeFile());
		return;
	}
	const auto &data = file.c_encryptedFile();
	finishSent(
		randomId,
		EnvelopeFile{
			.id = data.vid().v,
			.accessHash = uint64(data.vaccess_hash().v),
			.size = int64(data.vsize().v),
			.dcId = data.vdc_id().v,
			.fingerprint = data.vkey_fingerprint().v,
		});
}

void Chat::dropSendingMedia(int64 msgId, bool storageRemoved) {
	const auto index = ensureHead(msgId);
	if (const auto item = session().data().message(
		_peer->id,
		MsgId(
		msgId))) {
		if (item->isSending()) {
			item->sendFailed();
		}
	}
	if (index >= 0) {
		ensurePayloadAt(index);
	}
	if (!storageRemoved && !_owner->removeHistoryRecords(id(), { msgId })) {
		_pendingRecordRemovals.emplace(msgId);
		_owner->scheduleChatStorageRetry(id());
		return;
	}
	if (index >= 0) {
		auto &record = _history[index];
		_randomIdToMsgId.remove(record.randomId);
		scrubRecordMedia(record);
		WipeRecord(record);
		eraseRecordAt(index);
	}
	invalidateSearchCache();
}

void Chat::rememberVerifiedSticker(
		Storage::details::DeletionTarget target,
		not_null<DocumentData*> document,
		const QString &shortName) {
	const auto index = ensureHead(target.msgId);
	if (index < 0 || _history[index].randomId != target.randomId
		|| !recordAccessible(MsgId(target.msgId))) {
		return;
	}
	ensurePayloadAt(index);
	auto &record = _history[index];
	if (record.externalStickerVerified || record.payloadUnreadable) {
		return;
	}
	if (const auto media = BuildExternalDocument(document, shortName)) {
		auto updated = record;
		updated.mediaTl = SerializeMedia(*media, document->fileReference());
		updated.externalStickerVerified = true;
		if (writeRecord(updated, true)) {
			record = std::move(updated);
		}
	}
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
