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
#include "secret_chats/secret_chats_encryption.h"
#include "secret_chats/secret_chats_instance.h"
#include "secret_chats/secret_chats_media.h"
#include "storage/storage_account.h"

namespace SecretChats {

MessageFlags MediaFlags(const HistoryRecord &record) {
	return record.out
		? MessageFlags(MessageFlag::Outgoing)
		: MessageFlags(record.unread
			? MessageFlag::ClientSideUnread
			: MessageFlag());
}

void Chat::applyInboundMedia(
		const PendingInbound &message,
		uint64 randomId,
		int32 ttl,
		const SecretApi::MTPDecryptedMessageMedia &media) {
	if (!_seenRandomIds.emplace(randomId).second) {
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
		std::max(ttl, 0),
		message.date,
		media,
		message.file);
}

void Chat::addMediaMessage(
		int64 msgId,
		uint64 randomId,
		bool out,
		bool unread,
		int32 ttl,
		TimeId date,
		const SecretApi::MTPDecryptedMessageMedia &media,
		const EnvelopeFile &file) {
	rememberItem(randomId, msgId);
	_history.push_back({
		.msgId = msgId,
		.randomId = randomId,
		.out = out,
		.unread = unread,
		.ttl = ttl,
		.date = date,
		.mediaTl = SerializeMedia(media),
		.file = file,
	});
	persistHistory();
	materializeMediaItem(_history.back());
}

HistoryItem *Chat::materializeMediaItem(const HistoryRecord &record) {
	const auto media = ParseMedia(record.mediaTl);
	auto materialized = media
		? MaterializeMedia(
			&session(),
			record.file,
			*media,
			record.date)
		: std::nullopt;
	if (!materialized) {
		LOG(
			("SecretChats Error: could not materialize media %1 "
				"in chat %2."
			).arg(
				record.msgId
			).arg(_state.rawId));
	}
	auto fields = HistoryItemCommonFields{
		.id = MsgId(record.msgId),
		.flags = MediaFlags(record),
		.from = record.out ? session().userPeerId() : user()->id,
		.date = record.date,
	};
	const auto history = this->history();
	const auto caption = materialized
		? TextWithEntities{ materialized->caption }
		: tr::marked();
	return !materialized
		? history->addNewLocalMessage(
			std::move(fields),
			tr::marked(),
			MTP_messageMediaUnsupported())
		: materialized->photo
		? history->addNewLocalMessage(
			std::move(fields),
			not_null<PhotoData*>(materialized->photo),
			caption)
		: history->addNewLocalMessage(
			std::move(fields),
			not_null<DocumentData*>(materialized->document),
			caption);
}

} // namespace SecretChats
