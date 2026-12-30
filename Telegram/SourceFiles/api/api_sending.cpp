/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "api/api_sending.h"

#include "api/api_media.h"
#include "api/api_text_entities.h"
#include "apiwrap.h"
#include "base/random.h"
#include "chat_helpers/message_field.h" // ConvertTextTagsToEntities.
#include "chat_helpers/stickers_dice_pack.h" // DicePacks::kDiceString.
#include "data/business/data_shortcut_messages.h"
#include "data/components/ephemeral_messages.h"
#include "data/components/welcome_messages.h"
#include "data/stickers/data_stickers.h"
#include "data/stickers/data_stickers_settings.h"
#include "data/data_changes.h"
#include "data/data_channel.h" // ChannelData::addsSignature.
#include "data/data_document.h"
#include "data/data_file_origin.h"
#include "data/data_forum.h"
#include "data/data_histories.h"
#include "data/data_media_types.h"
#include "data/data_photo.h"
#include "data/data_secret_chat.h"
#include "data/data_session.h"
#include "data/data_user.h" // UserData::name
#include "history/history.h"
#include "history/history_item.h"
#include "history/history_item_helpers.h" // NewMessageFlags.
#include "lang/lang_keys.h"
#include "main/main_app_config.h"
#include "main/main_session.h"
#include "mainwidget.h"
#include "secret_chats/secret_chats_attach.h"
#include "secret_chats/secret_chats_instance.h"
#include "storage/file_upload.h"
#include "storage/localimageloader.h"
#include "ui/chat/attach/attach_prepare.h"
#include "ui/text/text_entity.h" // TextWithEntities.
#include "ui/toast/toast.h"
#include "ui/item_text_options.h" // Ui::ItemTextOptions.

namespace Api {
namespace {

void InnerFillMessagePostFlags(
		const SendOptions &options,
		not_null<PeerData*> peer,
		MessageFlags &flags) {
	if (ShouldSendSilent(peer, options)) {
		flags |= MessageFlag::Silent;
	}
	if (!peer->amAnonymous()
		|| (!peer->isBroadcast()
			&& options.sendAs
			&& options.sendAs != peer)) {
		flags |= MessageFlag::HasFromId;
	}
	const auto channel = peer->asBroadcast();
	if (!channel) {
		return;
	}
	flags |= MessageFlag::Post;
	// Don't display views and author of a new post when it's scheduled.
	if (options.scheduled) {
		return;
	}
	flags |= MessageFlag::HasViews;
	if (channel->addsSignature()) {
		flags |= MessageFlag::HasPostAuthor;
	}
}

[[nodiscard]] int FillSendMediaOptionFlags(
		SendOptions &options,
		not_null<PeerData*> peer,
		MessageFlags &flags,
		MTPmessages_SendMedia::Flags &sendFlags) {
	const auto starsPaid = std::min(
		peer->starsPerMessageChecked(),
		options.starsApproved);
	if (options.scheduled) {
		flags |= MessageFlag::IsOrWasScheduled;
		sendFlags |= MTPmessages_SendMedia::Flag::f_schedule_date;
		if (options.scheduleRepeatPeriod) {
			sendFlags |= MTPmessages_SendMedia::Flag::f_schedule_repeat_period;
		}
	}
	if (options.shortcutId) {
		flags |= MessageFlag::ShortcutMessage;
		sendFlags |= MTPmessages_SendMedia::Flag::f_quick_reply_shortcut;
	}
	if (options.effectId) {
		sendFlags |= MTPmessages_SendMedia::Flag::f_effect;
	}
	if (options.suggest) {
		sendFlags |= MTPmessages_SendMedia::Flag::f_suggested_post;
	}
	if (options.invertCaption) {
		flags |= MessageFlag::InvertMedia;
		sendFlags |= MTPmessages_SendMedia::Flag::f_invert_media;
	}
	if (starsPaid) {
		options.starsApproved -= starsPaid;
		sendFlags |= MTPmessages_SendMedia::Flag::f_allow_paid_stars;
	}
	return starsPaid;
}

void SendSimpleMedia(SendAction action, MTPInputMedia inputMedia) {
	const auto history = action.history;
	const auto peer = history->peer;
	const auto session = &history->session();
	const auto api = &session->api();

	action.clearDraft = false;
	action.generateLocal = false;
	api->sendAction(action);

	if (!action.options.scheduled
		&& !action.options.shortcutId
		&& session->ephemeralMessages().sendSimpleMedia(
			history,
			action.replyTo,
			inputMedia)) {
		api->finishForwarding(action);
		return;
	}

	if (action.replyTo.messageId
		&& !IsServerMsgId(action.replyTo.messageId.msg)
		&& !session->data().message(action.replyTo.messageId)) {
		action.replyTo = {
			.messageId = (action.replyTo.topicRootId
				? FullMsgId(peer->id, action.replyTo.topicRootId)
				: FullMsgId()),
			.topicRootId = action.replyTo.topicRootId,
			.monoforumPeerId = action.replyTo.monoforumPeerId,
		};
	}

	const auto randomId = base::RandomValue<uint64>();

	auto flags = NewMessageFlags(peer);
	auto sendFlags = MTPmessages_SendMedia::Flags(0);
	if (action.replyTo) {
		flags |= MessageFlag::HasReplyInfo;
		sendFlags |= MTPmessages_SendMedia::Flag::f_reply_to;
	}
	const auto silentPost = ShouldSendSilent(peer, action.options);
	InnerFillMessagePostFlags(action.options, peer, flags);
	if (silentPost) {
		sendFlags |= MTPmessages_SendMedia::Flag::f_silent;
	}
	const auto sendAs = action.options.sendAs;
	if (sendAs) {
		sendFlags |= MTPmessages_SendMedia::Flag::f_send_as;
	}
	const auto messagePostAuthor = peer->isBroadcast()
		? session->user()->name()
		: QString();
	const auto starsPaid = FillSendMediaOptionFlags(
		action.options,
		peer,
		flags,
		sendFlags);

	auto &histories = history->owner().histories();
	histories.sendPreparedMessage(
		history,
		action.replyTo,
		randomId,
		Data::Histories::PrepareMessage<MTPmessages_SendMedia>(
			MTP_flags(sendFlags),
			peer->input(),
			Data::Histories::ReplyToPlaceholder(),
			std::move(inputMedia),
			MTPstring(),
			MTPVector<MTPTranscriptionTimestamp>(), // transcription_timestamps
			MTP_long(randomId),
			MTPReplyMarkup(),
			MTPvector<MTPMessageEntity>(),
			MTP_int(action.options.scheduled),
			MTP_int(action.options.scheduleRepeatPeriod),
			(sendAs ? sendAs->input() : MTP_inputPeerEmpty()),
			Data::ShortcutIdToMTP(session, action.options.shortcutId),
			MTP_long(action.options.effectId),
			MTP_long(starsPaid),
			SuggestToMTP(action.options.suggest)
		), [=](const MTPUpdates &result, const MTP::Response &response) {
	}, [=](const MTP::Error &error, const MTP::Response &response) {
		api->sendMessageFail(error, peer, randomId);
	});

	api->finishForwarding(action);
}

[[nodiscard]] TextWithEntities PrepareExistingMediaCaption(
		const TextWithTags &caption) {
	auto result = TextWithEntities{
		caption.text,
		TextUtilities::ConvertTextTagsToEntities(caption.tags)
	};
	TextUtilities::Trim(result);
	return result;
}

template <typename MediaData>
void SendExistingMedia(
		MessageToSend &&message,
		not_null<MediaData*> media,
		Fn<MTPInputMedia()> inputMedia,
		Data::FileOrigin origin,
		std::optional<MsgId> localMessageId) {
	const auto history = message.action.history;
	const auto peer = history->peer;
	const auto session = &history->session();
	const auto api = &session->api();
	const auto welcomeTemplate = message.action.options.welcomeTemplate;

	if (welcomeTemplate
		&& session->welcomeMessages().count(history)
			>= Data::WelcomeMessagesLimit(session)) {
		return;
	}

	message.action.clearDraft = false;
	message.action.generateLocal = true;
	api->sendAction(message.action);

	const auto newId = FullMsgId(
		peer->id,
		localMessageId
			? (*localMessageId)
			: session->data().nextLocalMessageId());
	const auto randomId = welcomeTemplate
		? uint64(0)
		: base::RandomValue<uint64>();
	auto &action = message.action;
	const auto caption = PrepareExistingMediaCaption(message.textWithTags);
	const auto group = peer->isChat() || peer->isMegagroup();

	auto flags = NewMessageFlags(peer);
	auto sendFlags = MTPmessages_SendMedia::Flags(0);
	if (action.options.fromStickerSet && Data::DynamicPackOrder()) {
		sendFlags |= MTPmessages_SendMedia::Flag::f_update_stickersets_order;
	}
	if (welcomeTemplate) {
		flags &= ~MessageFlag::Outgoing;
		flags |= MessageFlag::FakeHistoryItem;
	}
	if (action.replyTo) {
		flags |= MessageFlag::HasReplyInfo;
		sendFlags |= MTPmessages_SendMedia::Flag::f_reply_to;
	}
	if (!welcomeTemplate
		&& !action.options.scheduled
		&& !action.options.shortcutId
		&& session->ephemeralMessages().wouldSendMedia(
			peer,
			action.replyTo,
			group ? caption.text : message.textWithTags.text)) {
		flags |= MessageFlag::Ephemeral;
	}
	const auto silentPost = ShouldSendSilent(peer, action.options);
	InnerFillMessagePostFlags(action.options, peer, flags);
	if (silentPost) {
		sendFlags |= MTPmessages_SendMedia::Flag::f_silent;
	}
	const auto sendAs = action.options.sendAs;
	if (sendAs) {
		sendFlags |= MTPmessages_SendMedia::Flag::f_send_as;
	}
	auto sentEntities = EntitiesToMTP(
		session,
		caption.entities,
		ConvertOption::SkipLocal);
	if (!sentEntities.v.isEmpty()) {
		sendFlags |= MTPmessages_SendMedia::Flag::f_entities;
	}
	const auto captionText = caption.text;
	const auto starsPaid = FillSendMediaOptionFlags(
		action.options,
		peer,
		flags,
		sendFlags);

	const auto item = history->addNewLocalMessage({
		.id = newId.msg,
		.flags = flags,
		.from = NewMessageFromId(action),
		.replyTo = action.replyTo,
		.date = NewMessageDate(action.options),
		.scheduleRepeatPeriod = action.options.scheduleRepeatPeriod,
		.shortcutId = action.options.shortcutId,
		.starsPaid = starsPaid,
		.postAuthor = NewMessagePostAuthor(action),
		.effectId = action.options.effectId,
		.suggest = HistoryMessageSuggestInfo(action.options),
		.mediaSpoiler = action.options.mediaSpoiler,
	}, media, caption);

	if (welcomeTemplate) {
		auto &welcome = session->welcomeMessages();
		welcome.appendSending(item);
		welcome.sendMedia(item, inputMedia(), origin, inputMedia);
		return;
	}

	session->data().registerMessageRandomId(randomId, newId);

	const auto replyTarget = session->data().message(
		action.replyTo.messageId);
	const auto scheduledToGroup = action.options.scheduled
		&& group
		&& !(replyTarget && replyTarget->isEphemeral());
	if (!scheduledToGroup
		&& session->ephemeralMessages().sendMedia(
			item,
			inputMedia(),
			origin,
			inputMedia)) {
		api->finishForwarding(action);
		return;
	}

	const auto performRequest = [=](const auto &repeatRequest) -> void {
		auto &histories = history->owner().histories();
		const auto session = &history->session();
		const auto usedFileReference = media->fileReference();
		histories.sendPreparedMessage(
			history,
			action.replyTo,
			randomId,
			Data::Histories::PrepareMessage<MTPmessages_SendMedia>(
				MTP_flags(sendFlags),
				peer->input(),
				Data::Histories::ReplyToPlaceholder(),
				inputMedia(),
				MTP_string(captionText),
				MTPVector<MTPTranscriptionTimestamp>(), // transcription_timestamps
				MTP_long(randomId),
				MTPReplyMarkup(),
				sentEntities,
				MTP_int(action.options.scheduled),
				MTP_int(action.options.scheduleRepeatPeriod),
				(sendAs ? sendAs->input() : MTP_inputPeerEmpty()),
				Data::ShortcutIdToMTP(session, action.options.shortcutId),
				MTP_long(action.options.effectId),
				MTP_long(starsPaid),
				SuggestToMTP(action.options.suggest)
			), [=](const MTPUpdates &result, const MTP::Response &response) {
		}, [=](const MTP::Error &error, const MTP::Response &response) {
			if (error.code() == 400
				&& error.type().startsWith(u"FILE_REFERENCE_"_q)) {
				api->refreshFileReference(origin, [=](const auto &result) {
					if (media->fileReference() != usedFileReference) {
						repeatRequest(repeatRequest);
					} else {
						api->sendMessageFail(error, peer, randomId, newId);
					}
				});
			} else {
				api->sendMessageFail(error, peer, randomId, newId);
			}
		});
	};
	performRequest(performRequest);

	api->finishForwarding(action);
}

struct MusicSendRequestItem {
	MusicSelectionItem item;
	not_null<HistoryItem*> localItem;
	FullMsgId localId;
	uint64 randomId = 0;
	TextWithEntities caption;
};

struct MusicRefreshItem {
	not_null<DocumentData*> document;
	Data::FileOrigin origin;
	QByteArray usedFileReference;
};

struct MusicSelectionState {
	SendAction action;
	std::vector<MusicSelectionItem> items;
	TextWithEntities caption;
	int offset = 0;
};

[[nodiscard]] MTPInputMedia PrepareMusicInputMedia(
		const MusicSelectionItem &item,
		bool spoiler) {
	using Flag = MTPDinputMediaDocument::Flag;
	return MTP_inputMediaDocument(
		MTP_flags(spoiler
			? Flag::f_spoiler
			: Flag(0)),
		item.document->mtpInput(),
		MTPInputPhoto(), // video_cover
		MTPint(), // ttl_seconds
		MTPint(), // video_timestamp
		MTPstring()); // query
}

[[nodiscard]] MTPInputSingleMedia PrepareMusicInputSingleMedia(
		not_null<Main::Session*> session,
		const MusicSendRequestItem &item,
		bool spoiler) {
	const auto entities = EntitiesToMTP(
		session,
		item.caption.entities,
		ConvertOption::SkipLocal);
	using Flag = MTPDinputSingleMedia::Flag;
	return MTP_inputSingleMedia(
		MTP_flags(!entities.v.isEmpty()
			? Flag::f_entities
			: Flag(0)),
		PrepareMusicInputMedia(item.item, spoiler),
		MTP_long(item.randomId),
		MTP_string(item.caption.text),
		entities);
}

void SendMusicSelectionBatch(
		const SendAction &action,
		std::vector<MusicSelectionItem> items,
		TextWithEntities caption,
		Fn<void(bool, int)> done) {
	Expects(!items.empty());

	const auto history = action.history;
	const auto peer = history->peer;
	const auto session = &history->session();
	const auto api = &session->api();
	const auto multi = (items.size() > 1);
	const auto groupId = multi ? base::RandomValue<uint64>() : uint64(0);

	auto flags = NewMessageFlags(peer);
	if (action.replyTo) {
		flags |= MessageFlag::HasReplyInfo;
	}
	if (!multi
		&& !action.options.scheduled
		&& !action.options.shortcutId
		&& session->ephemeralMessages().isEphemeralBotReply(
			action.replyTo.messageId)) {
		flags |= MessageFlag::Ephemeral;
	}
	InnerFillMessagePostFlags(action.options, peer, flags);
	if (action.options.scheduled) {
		flags |= MessageFlag::IsOrWasScheduled;
	}
	if (action.options.shortcutId) {
		flags |= MessageFlag::ShortcutMessage;
	}
	if (action.options.invertCaption) {
		flags |= MessageFlag::InvertMedia;
	}

	auto batchStarsPaid = 0;
	auto remainingStarsApproved = action.options.starsApproved;
	auto requests = std::vector<MusicSendRequestItem>();
	requests.reserve(items.size());
	for (auto i = 0; i != int(items.size()); ++i) {
		auto itemCaption = (i + 1 == int(items.size()))
			? caption
			: TextWithEntities();
		const auto newId = FullMsgId(
			peer->id,
			session->data().nextLocalMessageId());
		const auto randomId = base::RandomValue<uint64>();
		const auto messageStarsPaid = std::min(
			peer->starsPerMessageChecked(),
			remainingStarsApproved);
		remainingStarsApproved -= messageStarsPaid;
		batchStarsPaid += messageStarsPaid;

		session->data().registerMessageRandomId(randomId, newId);
		const auto localItem = history->addNewLocalMessage({
			.id = newId.msg,
			.flags = flags,
			.from = NewMessageFromId(action),
			.replyTo = action.replyTo,
			.date = NewMessageDate(action.options),
			.scheduleRepeatPeriod = action.options.scheduleRepeatPeriod,
			.shortcutId = action.options.shortcutId,
			.starsPaid = messageStarsPaid,
			.postAuthor = NewMessagePostAuthor(action),
			.groupedId = groupId,
			.effectId = action.options.effectId,
			.suggest = HistoryMessageSuggestInfo(action.options),
			.mediaSpoiler = action.options.mediaSpoiler,
		}, items[i].document, itemCaption);
		requests.push_back({
			.item = std::move(items[i]),
			.localItem = localItem,
			.localId = newId,
			.randomId = randomId,
			.caption = std::move(itemCaption),
		});
	}

	const auto failRequest = [=](const MTP::Error &error) {
		for (const auto &item : requests) {
			api->sendMessageFail(error, peer, item.randomId, item.localId);
		}
		if (done) {
			done(false, 0);
		}
	};

	const auto refreshItems = [=] {
		auto result = std::vector<MusicRefreshItem>();
		result.reserve(requests.size());
		for (const auto &item : requests) {
			if (!item.item.origin) {
				continue;
			}
			result.push_back({
				.document = item.item.document,
				.origin = item.item.origin,
				.usedFileReference = item.item.document->fileReference(),
			});
		}
		return result;
	}();
	if (!multi) {
		const auto &item = requests.front();
		if (session->ephemeralMessages().sendMedia(
				item.localItem,
				PrepareMusicInputMedia(
					item.item,
					action.options.mediaSpoiler))) {
			if (done) {
				done(true, 0);
			}
			return;
		}
	}

	const auto performRequest = [=](const auto &repeatRequest, bool refreshed)
			-> void {
		const auto sendAs = action.options.sendAs;
		const auto sent = [=](const MTPUpdates &, const MTP::Response &) {
			if (done) {
				done(true, batchStarsPaid);
			}
		};
		const auto retryOrFail = [=](
				const MTP::Error &error,
				const MTP::Response &response) {
			if (refreshed
				|| (error.code() != 400)
				|| !error.type().startsWith(u"FILE_REFERENCE_"_q)
				|| refreshItems.empty()) {
				failRequest(error);
				return;
			}
			const auto changed = std::make_shared<bool>(false);
			const auto left = std::make_shared<int>(int(refreshItems.size()));
			for (const auto &refresh : refreshItems) {
				api->refreshFileReference(refresh.origin, [=](const auto &) {
					*changed = *changed
						|| (refresh.document->fileReference()
							!= refresh.usedFileReference);
					if (!--*left) {
						if (*changed) {
							repeatRequest(repeatRequest, true);
						} else {
							failRequest(error);
						}
					}
				});
			}
		};
		if (!multi) {
			const auto &item = requests.front();
			const auto inputMedia = PrepareMusicInputMedia(
				item.item,
				action.options.mediaSpoiler);
			const auto entities = EntitiesToMTP(
				session,
				item.caption.entities,
				ConvertOption::SkipLocal);
			auto sendFlags = MTPmessages_SendMedia::Flags(0);
			if (action.replyTo) {
				sendFlags |= MTPmessages_SendMedia::Flag::f_reply_to;
			}
			if (ShouldSendSilent(peer, action.options)) {
				sendFlags |= MTPmessages_SendMedia::Flag::f_silent;
			}
			if (!entities.v.isEmpty()) {
				sendFlags |= MTPmessages_SendMedia::Flag::f_entities;
			}
			if (action.options.scheduled) {
				sendFlags |= MTPmessages_SendMedia::Flag::f_schedule_date;
				if (action.options.scheduleRepeatPeriod) {
					sendFlags |= MTPmessages_SendMedia::Flag::f_schedule_repeat_period;
				}
			}
			if (action.options.shortcutId) {
				sendFlags |= MTPmessages_SendMedia::Flag::f_quick_reply_shortcut;
			}
			if (sendAs) {
				sendFlags |= MTPmessages_SendMedia::Flag::f_send_as;
			}
			if (action.options.effectId) {
				sendFlags |= MTPmessages_SendMedia::Flag::f_effect;
			}
			if (action.options.suggest) {
				sendFlags |= MTPmessages_SendMedia::Flag::f_suggested_post;
			}
			if (action.options.invertCaption) {
				sendFlags |= MTPmessages_SendMedia::Flag::f_invert_media;
			}
			if (batchStarsPaid) {
				sendFlags |= MTPmessages_SendMedia::Flag::f_allow_paid_stars;
			}

			auto &histories = history->owner().histories();
			histories.sendPreparedMessage(
				history,
				action.replyTo,
				item.randomId,
				Data::Histories::PrepareMessage<MTPmessages_SendMedia>(
					MTP_flags(sendFlags),
					peer->input(),
					Data::Histories::ReplyToPlaceholder(),
					(action.options.price
						? MTPInputMedia(MTP_inputMediaPaidMedia(
							MTP_flags(0),
							MTP_long(action.options.price),
							MTP_vector<MTPInputMedia>(1, inputMedia),
							MTPstring()))
						: inputMedia),
					MTP_string(item.caption.text),
					MTPVector<MTPTranscriptionTimestamp>(), // transcription_timestamps
					MTP_long(item.randomId),
					MTPReplyMarkup(),
					entities,
					MTP_int(action.options.scheduled),
					MTP_int(action.options.scheduleRepeatPeriod),
					(sendAs ? sendAs->input() : MTP_inputPeerEmpty()),
					Data::ShortcutIdToMTP(session, action.options.shortcutId),
					MTP_long(action.options.effectId),
					MTP_long(batchStarsPaid),
					SuggestToMTP(action.options.suggest)),
				sent,
				retryOrFail);
			return;
		}

		using Flag = MTPmessages_SendMultiMedia::Flag;
		const auto sendFlags = Flag(0)
			| (action.replyTo ? Flag::f_reply_to : Flag(0))
			| (ShouldSendSilent(peer, action.options)
				? Flag::f_silent
				: Flag(0))
			| (action.options.scheduled
				? Flag::f_schedule_date
				: Flag(0))
			| (sendAs ? Flag::f_send_as : Flag(0))
			| (action.options.shortcutId
				? Flag::f_quick_reply_shortcut
				: Flag(0))
			| (action.options.effectId ? Flag::f_effect : Flag(0))
			| (action.options.invertCaption
				? Flag::f_invert_media
				: Flag(0))
			| (batchStarsPaid ? Flag::f_allow_paid_stars : Flag(0));

		auto media = QVector<MTPInputSingleMedia>();
		media.reserve(requests.size());
		for (const auto &item : requests) {
			media.push_back(PrepareMusicInputSingleMedia(
				session,
				item,
				action.options.mediaSpoiler));
		}

		auto &histories = history->owner().histories();
		histories.sendPreparedMessage(
			history,
			action.replyTo,
			uint64(0),
			Data::Histories::PrepareMessage<MTPmessages_SendMultiMedia>(
				MTP_flags(sendFlags),
				peer->input(),
				Data::Histories::ReplyToPlaceholder(),
				MTP_vector<MTPInputSingleMedia>(std::move(media)),
				MTP_int(action.options.scheduled),
				(sendAs ? sendAs->input() : MTP_inputPeerEmpty()),
				Data::ShortcutIdToMTP(session, action.options.shortcutId),
				MTP_long(action.options.effectId),
				MTP_long(batchStarsPaid)),
			sent,
			retryOrFail);
	};
	performRequest(performRequest, false);
}

} // namespace

bool IsEphemeralCommandMedia(const MessageToSend &message) {
	const auto &action = message.action;
	const auto peer = action.history->peer;
	return !action.options.scheduled
		&& (peer->isChat() || peer->isMegagroup())
		&& !message.textWithTags.text.isEmpty()
		&& peer->session().ephemeralMessages().hasEphemeralCommand(
			peer,
			PrepareExistingMediaCaption(message.textWithTags).text);
}

void SendSecretText(
		const MessageToSend &message,
		Fn<void(bool)> finished) {
	SendSecretTextWithId(
		message,
		finished
			? [done = std::move(finished)](MsgId id) { done(bool(id)); }
			: Fn<void(MsgId)>());
}

void SendSecretTextWithId(
		const MessageToSend &message,
		Fn<void(MsgId)> finished) {
	const auto history = message.action.history;
	const auto peer = history->peer->asSecretChat();
	Expects(peer != nullptr);

	auto &session = history->session();
	session.api().sendAction(message.action);
	auto text = TextWithEntities{
		message.textWithTags.text,
		TextUtilities::ConvertTextTagsToEntities(message.textWithTags.tags),
	};
	const auto flags = Ui::ItemTextOptions(history, session.user()).flags;
	TextUtilities::PrepareForSending(text, flags);
	const auto reply = message.action.replyTo.messageId;
	const auto replyTo = (reply.peer == peer->id) ? reply.msg : MsgId();
	auto bytes = size_t(text.text.size() + message.textWithTags.text.size())
		* sizeof(QChar);
	for (const auto &tag : message.textWithTags.tags) {
		bytes += sizeof(tag) + size_t(tag.id.size()) * sizeof(QChar);
	}
	for (const auto &entity : text.entities) {
		bytes += sizeof(entity)
			+ size_t(entity.data().size()) * sizeof(QChar);
	}
	const auto report = [finished = std::move(finished)](MsgId sent) {
		if (finished) {
			finished(sent);
		} else if (!sent) {
			Ui::Toast::Show(tr::lng_secret_message_not_saved(tr::now));
		}
	};
	auto submit = [
		peer,
		history,
		text = std::move(text),
		replyTo,
		silent = ShouldSendSilent(peer, message.action.options),
		draft = message.textWithTags,
		clear = message.action.clearDraft,
		report
	]() mutable -> SecretChats::Task<> {
		const auto sent = co_await peer->session().secretChats().sendText(
			peer,
			std::move(text),
			replyTo,
			silent);
		if (sent && clear) {
			const auto local = history->localDraft(MsgId(), PeerId());
			if (local
				&& local->textWithTags == draft
				&& local->reply.messageId.msg == replyTo) {
				history->clearLocalDraft(MsgId(), PeerId());
			}
		}
		report(sent);
	};
	auto &chats = session.secretChats();
	if (!chats.enqueue(submit, bytes)
		&& !chats.postControl(std::move(submit), bytes)) {
		report(MsgId());
	}
}

void SendExistingDocument(
		MessageToSend &&message,
		not_null<DocumentData*> document,
		std::optional<MsgId> localMessageId,
		Fn<void(MsgId)> created) {
	const auto peer = message.action.history->peer;
	if (const auto secret = peer->asSecretChat()) {
		peer->session().api().sendAction(message.action);
		peer->session().secretChats().sendExistingDocument(
			secret,
			document,
			message.textWithTags,
			(message.action.replyTo.messageId.peer == peer->id
				? message.action.replyTo.messageId.msg
				: MsgId()),
			ShouldSendSilent(peer, message.action.options),
			nullptr,
			std::move(created));
		return;
	}
	const auto spoiler = message.action.options.mediaSpoiler;
	const auto inputMedia = [=] {
		return PrepareExistingDocument(document, spoiler);
	};
	SendExistingMedia(
		std::move(message),
		document,
		inputMedia,
		document->stickerOrGifOrigin(),
		std::move(localMessageId));

	if (document->sticker()) {
		document->owner().stickers().incrementSticker(document);
	}
}

void ForwardSavedMusic(
		SendAction action,
		not_null<HistoryItem*> item,
		Fn<void(bool)> done) {
	Expects(item->isSavedMusicItem());

	const auto music = MusicSelectionItem{
		.document = item->media()->document(),
		.origin = item->fullId(),
	};
	const auto api = &action.history->session().api();
	action.clearDraft = false;
	action.generateLocal = true;
	api->sendAction(action);
	SendMusicSelectionBatch(
		action,
		{ music },
		{},
		[=](bool success, int) { done(success); });
	api->finishForwarding(action, false);
}

void SendMusicSelection(
		MessageToSend &&message,
		std::vector<MusicSelectionItem> items,
		Fn<void()> done) {
	if (items.empty()) {
		return;
	} else if (message.action.history->peer->isSecretChat()) {
		SecretChats::SendMusic(std::move(message), items);
		if (done) {
			done();
		}
		return;
	}

	auto caption = TextWithEntities{
		std::move(message.textWithTags.text),
		TextUtilities::ConvertTextTagsToEntities(message.textWithTags.tags)
	};
	TextUtilities::Trim(caption);

	const auto api = &message.action.history->session().api();

	message.action.clearDraft = false;
	message.action.generateLocal = true;
	api->sendAction(message.action);

	const auto state = std::make_shared<MusicSelectionState>(MusicSelectionState{
		.action = message.action,
		.items = std::move(items),
		.caption = std::move(caption),
	});
	const auto sendNext = [=](const auto &self) -> void {
		const auto count = int(state->items.size());
		if (state->offset == count) {
			api->finishForwarding(state->action);
			if (done) {
				done();
			}
			return;
		}
		const auto optionsRequireSingle = state->action.options.price
			|| state->action.options.scheduleRepeatPeriod
			|| state->action.options.suggest;
		const auto batchLimit = optionsRequireSingle
			? 1
			: Ui::MaxAlbumItems();
		const auto till = std::min(state->offset + batchLimit, count);
		auto batch = std::vector<MusicSelectionItem>();
		batch.reserve(till - state->offset);
		for (; state->offset != till; ++state->offset) {
			batch.push_back(std::move(state->items[state->offset]));
		}
		auto batchCaption = TextWithEntities();
		if (state->offset == count) {
			batchCaption = std::move(state->caption);
		}
		SendMusicSelectionBatch(
			state->action,
			std::move(batch),
			std::move(batchCaption),
			[=](bool, int paid) {
				state->action.options.starsApproved -= paid;
				self(self);
			});
	};
	sendNext(sendNext);
}

void SendExistingPhoto(
		MessageToSend &&message,
		not_null<PhotoData*> photo,
		std::optional<MsgId> localMessageId) {
	const auto inputMedia = [=] {
		return MTP_inputMediaPhoto(
			MTP_flags(0),
			photo->mtpInput(),
			MTPint(), // ttl_seconds
			MTPInputDocument()); // video
	};
	SendExistingMedia(
		std::move(message),
		photo,
		inputMedia,
		Data::FileOrigin(),
		std::move(localMessageId));
}

bool SendDice(MessageToSend &message) {
	const auto full = QStringView(message.textWithTags.text).trimmed();
	auto length = 0;
	if (!Ui::Emoji::Find(full.data(), full.data() + full.size(), &length)
		|| length != full.size()
		|| !message.textWithTags.tags.isEmpty()) {
		return false;
	}
	const auto &config = message.action.history->session().appConfig();
	static const auto hardcoded = std::vector<QString>{
		Stickers::DicePacks::kDiceString,
		Stickers::DicePacks::kDartString,
		Stickers::DicePacks::kSlotString,
		Stickers::DicePacks::kFballString,
		Stickers::DicePacks::kFballString + QChar(0xFE0F),
		Stickers::DicePacks::kBballString,
	};
	const auto list = config.get<std::vector<QString>>(
		"emojies_send_dice",
		hardcoded);
	const auto emoji = full.toString();
	if (!ranges::contains(list, emoji)) {
		return false;
	}
	const auto history = message.action.history;
	const auto peer = history->peer;
	const auto session = &history->session();
	const auto api = &session->api();

	message.textWithTags = TextWithTags();
	message.action.clearDraft = false;
	message.action.generateLocal = true;

	auto &action = message.action;
	api->sendAction(action);

	const auto newId = FullMsgId(
		peer->id,
		session->data().nextLocalMessageId());
	const auto randomId = base::RandomValue<uint64>();

	auto &histories = history->owner().histories();
	auto flags = NewMessageFlags(peer);
	auto sendFlags = MTPmessages_SendMedia::Flags(0);
	if (action.replyTo) {
		flags |= MessageFlag::HasReplyInfo;
		sendFlags |= MTPmessages_SendMedia::Flag::f_reply_to;
	}
	const auto silentPost = ShouldSendSilent(peer, action.options);
	InnerFillMessagePostFlags(action.options, peer, flags);
	if (silentPost) {
		sendFlags |= MTPmessages_SendMedia::Flag::f_silent;
	}
	const auto sendAs = action.options.sendAs;
	if (sendAs) {
		sendFlags |= MTPmessages_SendMedia::Flag::f_send_as;
	}
	if (action.options.scheduled) {
		flags |= MessageFlag::IsOrWasScheduled;
		sendFlags |= MTPmessages_SendMedia::Flag::f_schedule_date;
		if (action.options.scheduleRepeatPeriod) {
			sendFlags |= MTPmessages_SendMedia::Flag::f_schedule_repeat_period;
		}
	}
	if (action.options.shortcutId) {
		flags |= MessageFlag::ShortcutMessage;
		sendFlags |= MTPmessages_SendMedia::Flag::f_quick_reply_shortcut;
	}
	if (action.options.effectId) {
		sendFlags |= MTPmessages_SendMedia::Flag::f_effect;
	}
	if (action.options.suggest) {
		sendFlags |= MTPmessages_SendMedia::Flag::f_suggested_post;
	}
	if (action.options.invertCaption) {
		flags |= MessageFlag::InvertMedia;
		sendFlags |= MTPmessages_SendMedia::Flag::f_invert_media;
	}
	const auto starsPaid = std::min(
		peer->starsPerMessageChecked(),
		action.options.starsApproved);
	if (starsPaid) {
		action.options.starsApproved -= starsPaid;
		sendFlags |= MTPmessages_SendMedia::Flag::f_allow_paid_stars;
	}

	session->data().registerMessageRandomId(randomId, newId);

	auto seed = QByteArray(32, Qt::Uninitialized);
	base::RandomFill(bytes::make_detached_span(seed));
	const auto stake = action.options.stakeSeedHash.isEmpty()
		? 0
		: action.options.stakeNanoTon;
	history->addNewLocalMessage({
		.id = newId.msg,
		.flags = flags,
		.from = NewMessageFromId(action),
		.replyTo = action.replyTo,
		.date = NewMessageDate(action.options),
		.scheduleRepeatPeriod = action.options.scheduleRepeatPeriod,
		.shortcutId = action.options.shortcutId,
		.starsPaid = starsPaid,
		.postAuthor = NewMessagePostAuthor(action),
		.effectId = action.options.effectId,
		.suggest = HistoryMessageSuggestInfo(action.options),
	}, TextWithEntities(), MTP_messageMediaDice(
		MTP_flags(stake
			? MTPDmessageMediaDice::Flag::f_game_outcome
			: MTPDmessageMediaDice::Flag()),
		MTP_int(0),
		MTP_string(emoji),
		MTP_messages_emojiGameOutcome(
			MTP_bytes(seed),
			MTP_long(stake),
			MTP_long(0))));
	histories.sendPreparedMessage(
		history,
		action.replyTo,
		randomId,
		Data::Histories::PrepareMessage<MTPmessages_SendMedia>(
			MTP_flags(sendFlags),
			peer->input(),
			Data::Histories::ReplyToPlaceholder(),
			(stake
				? MTP_inputMediaStakeDice(
					MTP_bytes(action.options.stakeSeedHash),
					MTP_long(stake),
					MTP_bytes(seed))
				: MTP_inputMediaDice(MTP_string(emoji))),
			MTP_string(),
			MTPVector<MTPTranscriptionTimestamp>(), // transcription_timestamps
			MTP_long(randomId),
			MTPReplyMarkup(),
			MTP_vector<MTPMessageEntity>(),
			MTP_int(action.options.scheduled),
			MTP_int(action.options.scheduleRepeatPeriod),
			(sendAs ? sendAs->input() : MTP_inputPeerEmpty()),
			Data::ShortcutIdToMTP(session, action.options.shortcutId),
			MTP_long(action.options.effectId),
			MTP_long(starsPaid),
			SuggestToMTP(action.options.suggest)
		), [=](const MTPUpdates &result, const MTP::Response &response) {
	}, [=](const MTP::Error &error, const MTP::Response &response) {
		api->sendMessageFail(error, peer, randomId, newId);
	});
	api->finishForwarding(action);
	return true;
}

void SendLocation(SendAction action, float64 lat, float64 lon) {
	if (action.history->peer->isSecretChat()) {
		SecretChats::SendLocation(action, lat, lon);
		return;
	}
	SendSimpleMedia(
		action,
		MTP_inputMediaGeoPoint(
			MTP_inputGeoPoint(
				MTP_flags(0),
				MTP_double(lat),
				MTP_double(lon),
				MTPint()))); // accuracy_radius
}

void FillMessagePostFlags(
		const SendAction &action,
		not_null<PeerData*> peer,
		MessageFlags &flags) {
	InnerFillMessagePostFlags(action.options, peer, flags);
}

MTPmessages_SendMedia::Flags PrepareSendMedia(
		not_null<Main::Session*> session,
		SendAction &action,
		int &starsPaid) {
	StripEphemeralReply(action);
	session->api().sendAction(action);

	const auto history = action.history;
	const auto peer = history->peer;
	const auto topicRootId = action.replyTo.messageId
		? action.replyTo.topicRootId
		: 0;
	const auto monoforumPeerId = action.replyTo.monoforumPeerId;
	auto sendFlags = MTPmessages_SendMedia::Flags(0);
	if (action.replyTo) {
		sendFlags |= MTPmessages_SendMedia::Flag::f_reply_to;
	}
	const auto clearCloudDraft = action.clearDraft;
	if (clearCloudDraft) {
		sendFlags |= MTPmessages_SendMedia::Flag::f_clear_draft;
		history->clearLocalDraft(topicRootId, monoforumPeerId);
		history->clearCloudDraft(topicRootId, monoforumPeerId);
		history->startSavingCloudDraft(topicRootId, monoforumPeerId);
	}
	const auto silentPost = ShouldSendSilent(peer, action.options);
	starsPaid = std::min(
		peer->starsPerMessageChecked(),
		action.options.starsApproved);
	if (silentPost) {
		sendFlags |= MTPmessages_SendMedia::Flag::f_silent;
	}
	if (action.options.scheduled) {
		sendFlags |= MTPmessages_SendMedia::Flag::f_schedule_date;
		if (action.options.scheduleRepeatPeriod) {
			sendFlags |= MTPmessages_SendMedia::Flag::f_schedule_repeat_period;
		}
	}
	if (action.options.shortcutId) {
		sendFlags |= MTPmessages_SendMedia::Flag::f_quick_reply_shortcut;
	}
	if (action.options.effectId) {
		sendFlags |= MTPmessages_SendMedia::Flag::f_effect;
	}
	if (action.options.suggest) {
		sendFlags |= MTPmessages_SendMedia::Flag::f_suggested_post;
	}
	if (starsPaid) {
		action.options.starsApproved -= starsPaid;
		sendFlags |= MTPmessages_SendMedia::Flag::f_allow_paid_stars;
	}
	const auto sendAs = action.options.sendAs;
	if (sendAs) {
		sendFlags |= MTPmessages_SendMedia::Flag::f_send_as;
	}
	return sendFlags;
}

TextWithEntities PrepareConfirmedFileCaption(
		not_null<History*> history,
		const TextWithTags &caption) {
	auto result = TextWithEntities{
		caption.text,
		TextUtilities::ConvertTextTagsToEntities(caption.tags)
	};
	const auto prepareFlags = Ui::ItemTextOptions(
		history,
		history->session().user()).flags;
	TextUtilities::PrepareForSending(result, prepareFlags);
	TextUtilities::Trim(result);
	return result;
}

namespace {

struct ConfirmedLocalFile {
	std::shared_ptr<FilePrepareResult> file;
	not_null<History*> history;
	not_null<PeerData*> peer;
	FullMsgId newId;
	SendAction action;
	TextWithEntities caption;
	MTPMessageMedia media;
	MessageFlags flags = MessageFlags();
	HistoryItem *itemToEdit = nullptr;
	int starsPaid = 0;
};

[[nodiscard]] MessageFlags PrepareConfirmedFileFlags(
		not_null<Main::Session*> session,
		const SendAction &action,
		not_null<PeerData*> peer,
		const std::shared_ptr<FilePrepareResult> &file,
		const QString &caption,
		bool isEditing) {
	const auto welcomeTemplate = file->to.options.welcomeTemplate;
	const auto album = welcomeTemplate ? nullptr : file->album.lock();
	const auto groupId = album ? album->groupId : uint64(0);
	auto flags = isEditing ? MessageFlags() : NewMessageFlags(peer);
	if (welcomeTemplate) {
		flags &= ~MessageFlag::Outgoing;
		flags |= MessageFlag::FakeHistoryItem;
	}
	if (file->to.replyTo) {
		flags |= MessageFlag::HasReplyInfo;
	}
	if (!isEditing
		&& !welcomeTemplate
		&& !groupId
		&& !file->to.options.scheduled
		&& !file->to.options.shortcutId
		&& (file->to.options.groupEphemeralFileReply
			|| session->ephemeralMessages().wouldSendMedia(
				peer,
				file->to.replyTo,
				caption))) {
		flags |= MessageFlag::Ephemeral;
	}
	FillMessagePostFlags(action, peer, flags);
	if (file->to.options.scheduled) {
		flags |= MessageFlag::IsOrWasScheduled;

		// Scheduled messages have no 'edited' badge.
		flags |= MessageFlag::HideEdited;
	}
	if (file->to.options.shortcutId) {
		flags |= MessageFlag::ShortcutMessage;

		// Shortcut messages have no 'edited' badge.
		flags |= MessageFlag::HideEdited;
	}
	const auto mediaTtlSeconds = (file->to.options.scheduled
		|| (file->type != SendMediaType::Photo
			&& file->type != SendMediaType::File))
		? crl::time()
		: file->to.options.ttlSeconds;
	if (file->type == SendMediaType::Audio
		|| file->type == SendMediaType::Round
		|| mediaTtlSeconds) {
		if (!peer->isChannel() || peer->isMegagroup()) {
			flags |= MessageFlag::MediaIsUnread;
		}
	}
	if (file->to.options.invertCaption) {
		flags |= MessageFlag::InvertMedia;
	}
	return flags;
}

[[nodiscard]] MTPMessageMedia PrepareConfirmedFileMedia(
		const std::shared_ptr<FilePrepareResult> &file) {
	const auto mediaTtlSeconds = (file->to.options.scheduled
		|| (file->type != SendMediaType::Photo
			&& file->type != SendMediaType::File))
		? crl::time()
		: file->to.options.ttlSeconds;
	return MTPMessageMedia([&] {
		if (file->type == SendMediaType::Photo) {
			using Flag = MTPDmessageMediaPhoto::Flag;
			return MTP_messageMediaPhoto(
				MTP_flags(Flag::f_photo
					| (file->spoiler ? Flag::f_spoiler : Flag())
					| (mediaTtlSeconds ? Flag::f_ttl_seconds : Flag())),
				file->photo,
				MTP_int(mediaTtlSeconds),
				MTPDocument()); // video
		} else if (file->type == SendMediaType::File) {
			using Flag = MTPDmessageMediaDocument::Flag;
			return MTP_messageMediaDocument(
				MTP_flags(Flag::f_document
					| (file->spoiler ? Flag::f_spoiler : Flag())
					| (file->videoCover ? Flag::f_video_cover : Flag())
					| (mediaTtlSeconds ? Flag::f_ttl_seconds : Flag())),
				file->document,
				MTPVector<MTPDocument>(), // alt_documents
				file->videoCover ? file->videoCover->photo : MTPPhoto(),
				MTPint(), // video_timestamp
				MTP_int(mediaTtlSeconds));
		} else if (file->type == SendMediaType::Audio) {
			const auto ttlSeconds = file->to.options.ttlSeconds;
			using Flag = MTPDmessageMediaDocument::Flag;
			return MTP_messageMediaDocument(
				MTP_flags(Flag::f_document
					| Flag::f_voice
					| (ttlSeconds ? Flag::f_ttl_seconds : Flag())
					| (file->videoCover ? Flag::f_video_cover : Flag())),
				file->document,
				MTPVector<MTPDocument>(), // alt_documents
				file->videoCover ? file->videoCover->photo : MTPPhoto(),
				MTPint(), // video_timestamp
				MTP_int(ttlSeconds));
		} else if (file->type == SendMediaType::Round) {
			using Flag = MTPDmessageMediaDocument::Flag;
			const auto ttlSeconds = file->to.options.ttlSeconds;
			return MTP_messageMediaDocument(
				MTP_flags(Flag::f_document
					| Flag::f_round
					| (ttlSeconds ? Flag::f_ttl_seconds : Flag())
					| (file->spoiler ? Flag::f_spoiler : Flag())),
				file->document,
				MTPVector<MTPDocument>(), // alt_documents
				MTPPhoto(), // video_cover
				MTPint(), // video_timestamp
				MTP_int(ttlSeconds));
		}
		Unexpected("Type in sendFilesConfirmed.");
	}());
}

[[nodiscard]] ConfirmedLocalFile PrepareConfirmedLocalFile(
		not_null<Main::Session*> session,
		const std::shared_ptr<FilePrepareResult> &file,
		int starsPaid) {
	const auto isEditing = (file->type != SendMediaType::Audio)
		&& (file->type != SendMediaType::Round)
		&& (file->to.replaceMediaOf != 0);
	const auto newId = FullMsgId(
		file->to.peer,
		(isEditing
			? file->to.replaceMediaOf
			: session->data().nextLocalMessageId()));
	const auto welcomeTemplate = file->to.options.welcomeTemplate;
	if (const auto album = welcomeTemplate ? nullptr : file->album.lock()) {
		const auto it = ranges::find(
			album->items,
			file->taskId,
			&SendingAlbum::Item::taskId);
		Assert(it != album->items.end());

		it->msgId = newId;
	}

	const auto itemToEdit = isEditing
		? session->data().message(newId)
		: nullptr;
	const auto history = session->data().history(file->to.peer);
	const auto peer = history->peer;

	if (!isEditing) {
		auto &histories = session->data().histories();
		file->to.replyTo.messageId = histories.convertTopicReplyToId(
			history,
			file->to.replyTo.messageId);
		file->to.replyTo.topicRootId = histories.convertTopicReplyToId(
			history,
			file->to.replyTo.topicRootId);
	}

	auto action = SendAction(history, file->to.options);
	action.clearDraft = false;
	action.replyTo = file->to.replyTo;
	action.generateLocal = true;
	action.replaceMediaOf = file->to.replaceMediaOf;

	auto caption = PrepareConfirmedFileCaption(history, file->caption);
	const auto flags = PrepareConfirmedFileFlags(
		session,
		action,
		peer,
		file,
		caption.text,
		isEditing);

	return ConfirmedLocalFile{
		file,
		history,
		peer,
		newId,
		action,
		std::move(caption),
		PrepareConfirmedFileMedia(file),
		flags,
		itemToEdit,
		starsPaid,
	};
}

void AddConfirmedLocalPlaceholder(const ConfirmedLocalFile &local) {
	if (local.itemToEdit) {
		auto edition = HistoryMessageEdition();
		edition.isEditHide = (local.flags & MessageFlag::HideEdited);
		edition.editDate = 0;
		edition.ttl = 0;
		edition.mtpMedia = &local.media;
		edition.textWithEntities = local.caption;
		edition.invertMedia = local.file->to.options.invertCaption;
		edition.useSameViews = true;
		edition.useSameForwards = true;
		edition.useSameMarkup = true;
		edition.useSameReplies = true;
		edition.useSameReactions = true;
		edition.useSameSuggest = true;
		edition.savePreviousMedia = true;
		local.itemToEdit->applyEdition(std::move(edition));
		return;
	}

	const auto welcomeTemplate = local.file->to.options.welcomeTemplate;
	const auto album = welcomeTemplate
		? nullptr
		: local.file->album.lock();
	const auto target = local.history->owner().message(
		local.file->to.replyTo.messageId);
	const auto plain = welcomeTemplate
		|| (local.flags & MessageFlag::Ephemeral)
		|| (target && target->isEphemeral());
	const auto item = local.history->addNewLocalMessage({
		.id = local.newId.msg,
		.flags = local.flags,
		.from = NewMessageFromId(local.action),
		.replyTo = local.file->to.replyTo,
		.date = NewMessageDate(local.file->to.options),
		.scheduleRepeatPeriod = local.file->to.options.scheduleRepeatPeriod,
		.shortcutId = local.file->to.options.shortcutId,
		.starsPaid = local.starsPaid,
		.postAuthor = NewMessagePostAuthor(local.action),
		.groupedId = album ? album->groupId : uint64(0),
		.effectId = local.file->to.options.effectId,
		.suggest = HistoryMessageSuggestInfo(local.file->to.options),
		.transcription = (plain
			? HistoryTranscription()
			: local.file->transcription),
	}, local.caption, local.media);
	if (welcomeTemplate) {
		local.history->session().welcomeMessages().appendSending(item);
	}
	if (album && album->failed) {
		item->sendFailed();
		local.history->session().uploader().cancel(local.newId);
	}
}

[[nodiscard]] bool TargetsDiscardedTopic(
		not_null<Main::Session*> session,
		const std::shared_ptr<FilePrepareResult> &file) {
	const auto rootId = file->to.replyTo.topicRootId;
	if (!IsClientMsgId(rootId)) {
		return false;
	}
	const auto history = session->data().history(file->to.peer);
	const auto forum = history->asForum();
	const auto &histories = session->data().histories();
	return !(forum && forum->creating(rootId))
		&& IsClientMsgId(histories.convertTopicReplyToId(history, rootId));
}

[[nodiscard]] bool FlushPreparedMusicBatch(
		not_null<Main::Session*> session,
		const std::shared_ptr<FilePrepareResult> &sample) {
	const auto album = sample->album.lock();
	if (!album || !album->preparedMusicBatching()) {
		return false;
	}
	auto files = album->takePreparedMusic();
	if (files.empty()) {
		return false;
	} else if (TargetsDiscardedTopic(session, files.front())) {
		return true;
	}

	const auto peer = session->data().history(files.front()->to.peer)->peer;
	auto remainingStarsApproved = album->options.starsApproved;
	auto locals = std::vector<ConfirmedLocalFile>();
	locals.reserve(files.size());
	for (const auto &file : files) {
		const auto starsPaid = std::min(
			peer->starsPerMessageChecked(),
			remainingStarsApproved);
		remainingStarsApproved -= starsPaid;
		locals.push_back(PrepareConfirmedLocalFile(session, file, starsPaid));
	}

	auto notifyHistory = false;
	for (const auto &local : locals) {
		session->api().sendAction(local.action);
		AddConfirmedLocalPlaceholder(local);
		notifyHistory = notifyHistory
			|| (!local.itemToEdit
				&& !local.file->to.options.welcomeTemplate);
	}
	for (const auto &local : locals) {
		session->uploader().upload(local.newId, local.file);
	}

	if (notifyHistory) {
		session->data().sendHistoryChangeNotifications();
		session->changes().historyUpdated(
			locals.front().history,
			(locals.front().action.options.scheduled
				? Data::HistoryUpdate::Flag::ScheduledSent
				: Data::HistoryUpdate::Flag::MessageSent));
	}
	return true;
}

} // namespace

void SendConfirmedFile(
		not_null<Main::Session*> session,
		const std::shared_ptr<FilePrepareResult> &file) {
	if (peerIsSecretChat(file->to.peer)) {
		const auto peer = session->data().peerLoaded(file->to.peer);
		if (!peer) {
			return;
		}
		auto action = SendAction(
			session->data().history(peer),
			file->to.options);
		action.clearDraft = false;
		action.replyTo = file->to.replyTo;
		session->api().sendAction(action);
		session->secretChats().postFile(peer->asSecretChat(), file);
		return;
	}
	const auto welcomeTemplate = file->to.options.welcomeTemplate;
	if (welcomeTemplate && file->to.replaceMediaOf) {
		return;
	}
	if (welcomeTemplate) {
		const auto history = session->data().history(file->to.peer);
		if (session->welcomeMessages().count(history)
			>= Data::WelcomeMessagesLimit(session)) {
			return;
		}
	}
	if (FlushPreparedMusicBatch(session, file)
		|| TargetsDiscardedTopic(session, file)) {
		return;
	}

	const auto history = session->data().history(file->to.peer);
	const auto local = PrepareConfirmedLocalFile(
		session,
		file,
		std::min(
			history->peer->starsPerMessageChecked(),
			file->to.options.starsApproved));
	session->uploader().upload(local.newId, file);
	session->api().sendAction(local.action);
	AddConfirmedLocalPlaceholder(local);

	if (local.itemToEdit) {
		return;
	}
	if (welcomeTemplate) {
		return;
	}

	session->data().sendHistoryChangeNotifications();
	session->changes().historyUpdated(
		local.history,
		(local.action.options.scheduled
			? Data::HistoryUpdate::Flag::ScheduledSent
			: Data::HistoryUpdate::Flag::MessageSent));
}

void FailAlbumUpload(
		not_null<Main::Session*> session,
		not_null<SendingAlbum*> album,
		const QString &error) {
	album->failed = true;
	for (const auto &part : album->items) {
		const auto item = session->data().message(part.msgId);
		if (!item || !item->isSending()) {
			continue;
		}
		const auto randomId = part.randomId
			? part.randomId
			: base::RandomValue<uint64>();
		session->api().sendMessageFail(
			error,
			item->history()->peer,
			randomId,
			part.msgId);
		session->uploader().cancel(part.msgId);
	}
}

} // namespace Api
