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
#include "history/history_item_helpers.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "secret_chats/secret_chats_chat.h"
#include "secret_chats/secret_chats_chat_helpers.h"
#include "secret_chats/secret_chats_encryption.h"
#include "secret_chats/secret_chats_entities.h"
#include "secret_chats/secret_chats_instance.h"
#include "secret_chats/secret_chats_media.h"
#include "storage/storage_account.h"

namespace SecretChats {

using ChatHelpers::kMaxInboundTtl;

using ChatHelpers::BuildWrapper;
using ChatHelpers::RecordEntities;

FullMsgId Chat::sendFile(
		uint64 fileId,
		const FileSecret &secret,
		const SecretApi::MTPDecryptedMessageMedia &media,
		const TextWithEntities &caption,
		const MTPMessageMedia &previewMedia,
		DocumentData *previewDocument,
		uint64 groupedId,
		MsgId replyTo,
		int32 ttlOverride) {
	Expects(_state.state == State::Ready);
	Expects(secret.valid());

	const auto randomId = allocateRandomId();
	const auto msgId = ++_state.lastMsgId;
	const auto date = base::unixtime::now();
	const auto ttl = (ttlOverride > 0) ? ttlOverride : _state.ttl;
	const auto replyToRandomId = replyRandomIdFor(replyTo);
	const auto entities = EntitiesToSecret(
		caption.entities,
		entityLayer());
	const auto entitiesTl = SerializeEntities(entities);
	rememberItem(randomId, msgId);
	_history.push_back({
		.msgId = msgId,
		.randomId = randomId,
		.out = true,
		.ttl = ttl,
		.date = date,
		.entitiesTl = entitiesTl,
		.mediaTl = SerializeMedia(media),
		.groupedId = groupedId,
		.replyToRandomId = replyToRandomId,
	});
	logAppend(_history.back());
	if (arrivalWindowed()) {
		materializeArrived(int(_history.size()) - 1);
	} else {
		const auto shownCaption = TextWithEntities{
			caption.text,
			RecordEntities(_history.back(), caption.text),
		};
		const auto itemReplyTo = recordReplyTo(_history.back());
		auto fields = HistoryItemCommonFields{
			.id = MsgId(msgId),
			.flags = NewMessageFlags(_peer)
				| MessageFlag::HasFromId
				| (itemReplyTo
					? MessageFlag::HasReplyInfo
					: MessageFlag()),
			.from = session().userPeerId(),
			.replyTo = itemReplyTo,
			.date = date,
			.groupedId = groupedId,
			.mediaSpoiler = isCovered(_history.back()),
		};
		if (previewDocument) {
			history()->addNewLocalMessage(
				std::move(fields),
				previewDocument,
				shownCaption);
		} else {
			history()->addNewLocalMessage(
				std::move(fields),
				shownCaption,
				previewMedia);
		}
	}

	_pendingUploads[msgId] = {
		.randomId = randomId,
		.fileId = fileId,
		.fingerprint = FileFingerprint(secret),
		.ttl = ttl,
		.mediaTl = SerializeMedia(media),
		.entitiesTl = entitiesTl,
		.groupedId = groupedId,
		.replyToRandomId = replyToRandomId,
	};
	return { _peer->id, MsgId(msgId) };
}

void Chat::sendUploadedFile(int64 msgId, const Api::RemoteFileInfo &info) {
	const auto i = _pendingUploads.find(msgId);
	if (i == end(_pendingUploads)) {
		return;
	}
	auto pending = std::move(i->second);
	_pendingUploads.erase(i);
	if (_state.state == State::Ready) {
		enqueueUploadedFile(msgId, pending, info);
	} else {
		LOG(
			("SecretChats Error: upload finished for not-ready "
				"chat %1."
			).arg(_state.rawId));
	}
	WipeAndClear(pending.mediaTl);
	WipeAndClear(pending.entitiesTl);
}

void Chat::enqueueUploadedFile(
		int64 msgId,
		const PendingUpload &pending,
		const Api::RemoteFileInfo &info) {
	const auto media = ParseMedia(pending.mediaTl);
	if (!media) {
		LOG(("SecretChats Error: lost media for upload in chat %1."
			).arg(_state.rawId));
		return;
	}
	auto file = OutboxFile{
		.kind = OutboxFileKind::Uploaded,
		.id = pending.fileId,
		.fingerprint = pending.fingerprint,
	};
	info.file.match([&](const MTPDinputFile &data) {
		file.parts = data.vparts().v;
	}, [&](const MTPDinputFileBig &data) {
		file.parts = data.vparts().v;
		file.big = true;
	}, [&](const MTPDinputFileStoryDocument &) {
		LOG(("SecretChats Error: story document upload in chat %1."
			).arg(_state.rawId));
	});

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
	const auto seq = _state.outSeqNo;
	auto wrapper = BuildWrapper(_state, xIn(), message);
	enqueueAndSend({
		.seq = seq,
		.randomId = pending.randomId,
		.msgId = msgId,
		.wrapper = std::move(wrapper),
		.file = file,
	});
}

void Chat::applySentFile(
		uint64 randomId,
		TimeId date,
		const MTPEncryptedFile &file) {
	const auto op = opByRandomId(randomId);
	if (!op) {
		return;
	} else if (file.type() == mtpc_encryptedFileEmpty) {
		LOG(("SecretChats Error: empty file sent in chat "
			"%1.").arg(_state.rawId));
		const auto msgId = op->msgId;
		const auto i = ranges::find(
			_state.outbox,
			randomId,
			&OutboxOp::randomId);
		if (i != end(_state.outbox)) {
			outboxLogRemove(randomId);
			WipeAndClear(i->wrapper);
			_state.outbox.erase(i);
		}
		_sendRetries.remove(randomId);
		persist();
		dropSendingMedia(msgId);
		return;
	}
	const auto &data = file.c_encryptedFile();
	op->sent = true;
	_sendRetries.remove(randomId);
	op->file = {
		.kind = OutboxFileKind::Remote,
		.id = data.vid().v,
		.accessHash = uint64(data.vaccess_hash().v),
	};
	const auto envelope = EnvelopeFile{
		.id = data.vid().v,
		.accessHash = uint64(data.vaccess_hash().v),
		.size = int64(data.vsize().v),
		.dcId = data.vdc_id().v,
		.fingerprint = data.vkey_fingerprint().v,
	};
	outboxLogUpdate(*op);
	const auto i = ranges::find(
		_history,
		op->msgId,
		&HistoryRecord::msgId);
	if (i != end(_history)) {
		ensurePayloadAt(int(i - begin(_history)));
		i->file = envelope;
		i->fileValid = envelope.valid();
		logUpdatePayload(*i);
		if (const auto media = ParseMedia(i->mediaTl)) {
			RegisterFileSecret(
				&session(),
				envelope.id,
				*media,
				_state.id());
		}
	}
	persist();
	if (const auto item = outboxItem(*op)) {
		item->markSent();
		if (const auto media = item->media()) {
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

void Chat::dropSendingMedia(int64 msgId) {
	if (const auto item = session().data().message(
		_peer->id,
		MsgId(
		msgId))) {
		if (item->isSending()) {
			item->sendFailed();
		}
	}
	const auto i = ranges::find(_history, msgId, &HistoryRecord::msgId);
	if (i != end(_history)) {
		ensurePayloadAt(int(i - begin(_history)));
		_randomIdToMsgId.remove(i->randomId);
		scrubRecordMedia(*i);
		WipeRecord(*i);
		eraseRecordAt(int(i - begin(_history)));
		logRemove(msgId);
	}
}

void Chat::applyInboundMedia(
		const PendingInbound &message,
		uint64 randomId,
		int32 ttl,
		const QString &text,
		const QVector<SecretApi::MTPMessageEntity> &entities,
		const QString &viaBotName,
		const SecretApi::MTPDecryptedMessageMedia &media,
		uint64 groupedId,
		uint64 replyToRandomId) {
	if (!rememberRandomId(randomId)) {
		LOG(("SecretChats Info: duplicate random_id in chat %1."
			).arg(_state.rawId));
		return;
	}
	const auto msgId = ++_state.lastMsgId;
	addMediaMessage(
		msgId,
		randomId,
		false,
		true,
		std::clamp(ttl, 0, kMaxInboundTtl),
		message.date,
		media,
		message.file,
		text,
		entities,
		viaBotName,
		groupedId,
		replyToRandomId);
}

void Chat::addMediaMessage(
		int64 msgId,
		uint64 randomId,
		bool out,
		bool unread,
		int32 ttl,
		TimeId date,
		const SecretApi::MTPDecryptedMessageMedia &media,
		const EnvelopeFile &file,
		const QString &text,
		const QVector<SecretApi::MTPMessageEntity> &entities,
		const QString &viaBotName,
		uint64 groupedId,
		uint64 replyToRandomId) {
	rememberItem(randomId, msgId);
	_history.push_back({
		.msgId = msgId,
		.randomId = randomId,
		.out = out,
		.unread = unread,
		.ttl = ttl,
		.date = date,
		.text = text,
		.entitiesTl = SerializeEntities(entities),
		.mediaTl = SerializeMedia(media),
		.file = file,
		.groupedId = groupedId,
		.replyToRandomId = replyToRandomId,
		.viaBotName = viaBotName,
	});
	logAppend(_history.back());
	if (arrivalWindowed()) {
		materializeArrived(int(_history.size()) - 1);
		return;
	}
	materializeNewRecord(_history.back());
}

HistoryItem *Chat::createMaterializedMediaItem(const HistoryRecord &record) {
	const auto media = ParseMedia(record.mediaTl);
	auto materialized = media
		? MaterializeMedia(
			&session(),
			record.file,
			*media,
			record.date,
			_state.id())
		: std::nullopt;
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
		.mediaSpoiler = isCovered(record),
	};
	const auto history = this->history();
	const auto captionText = !record.text.isEmpty()
		? record.text
		: materialized
		? materialized->caption
		: QString();
	const auto caption = TextWithEntities{
		captionText,
		RecordEntities(record, captionText),
	};
	return !materialized
		? history->makeMessage(
			std::move(fields),
			tr::marked(),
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
