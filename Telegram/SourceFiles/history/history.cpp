/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/history.h"

#include "api/api_ai_compose_styles.h"
#include "api/api_chat_participants.h"
#include "api/api_text_entities.h"
#include "api/api_updates.h"
#include "apiwrap.h"
#include "base/options.h"
#include "base/unixtime.h"
#include "calls/calls_instance.h"
#include "core/application.h"
#include "core/ui_integration.h"
#include "data/business/data_shortcut_messages.h"
#include "data/components/credits.h"
#include "data/components/scheduled_messages.h"
#include "data/components/sponsored_messages.h"
#include "data/components/top_peers.h"
#include "data/notify/data_notify_settings.h"
#include "data/stickers/data_stickers.h"
#include "data/data_changes.h"
#include "data/data_channel.h"
#include "data/data_channel_admins.h"
#include "data/data_chat.h"
#include "data/data_chat_filters.h"
#include "data/data_cloud_themes.h"
#include "data/data_compose_stash.h"
#include "data/data_document.h"
#include "data/data_drafts.h"
#include "data/data_emoji_statuses.h"
#include "data/data_folder.h"
#include "data/data_forum.h"
#include "data/data_forum_topic.h"
#include "data/data_histories.h"
#include "data/data_history_messages.h"
#include "data/data_media_types.h"
#include "data/data_photo.h"
#include "data/data_poll.h"
#include "data/data_replies_list.h"
#include "data/data_saved_messages.h"
#include "data/data_saved_sublist.h"
#include "data/data_send_action.h"
#include "data/data_session.h"
#include "data/data_star_gift.h"
#include "data/data_todo_list.h"
#include "data/data_user.h"
#include "dialogs/ui/dialogs_layout.h"
#include "history/view/history_view_element.h"
#include "history/view/history_view_item_preview.h"
#include "history/view/history_view_translate_tracker.h"
#include "history/history_inner_widget.h"
#include "history/history_item.h"
#include "history/history_item_components.h"
#include "history/history_item_helpers.h"
#include "history/history_streamed_drafts.h"
#include "history/history_top_message_hint.h"
#include "history/history_translation.h"
#include "history/history_unread_things.h"
#include "iv/editor/iv_editor_session.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "mainwidget.h"
#include "mainwindow.h"
#include "mtproto/mtproto_config.h"
#include "payments/payments_checkout_process.h"
#include "spellcheck/spellcheck_types.h"
#include "storage/localstorage.h"
#include "storage/storage_account.h"
#include "storage/storage_facade.h"
#include "storage/storage_shared_media.h"
#include "support/support_helper.h"
#include "tgw/tgw_storage.h"
#include "ui/text/text_utilities.h"
#include "ui/toast/toast.h"
#include "ui/painter.h" // remove when History::paintUserpic accepts QPainter
#include "window/notifications_manager.h"
#include "window/window_session_controller.h"

#include "styles/style_dialogs.h"

#include <QtGui/QPainter>

namespace {

constexpr auto kNewBlockEachMessage = 50;
constexpr auto kSkipCloudDraftsFor = TimeId(2);
constexpr auto kCountUnreadMessagesLimit = 10000;

using UpdateFlag = Data::HistoryUpdate::Flag;

[[nodiscard]] HistoryItemCommonFields WithLocalFlag(
		HistoryItemCommonFields fields) {
	fields.flags |= MessageFlag::Local;
	return fields;
}

[[nodiscard]] Dialogs::UnreadState AdjustedForumUnreadState(
		Dialogs::UnreadState state) {
	const auto allMuted = (state.chats == state.chatsMuted);
	state.chatsMuted = (state.chats && allMuted) ? 1 : 0;
	state.chats = state.chats ? 1 : 0;
	return state;
}

[[nodiscard]] UserData *GuestChatBotForCurrentUser(
		not_null<HistoryItem*> item) {
	if (!item->isGuestChatBotMessage()) {
		return nullptr;
	}
	const auto guestChat = item->Get<HistoryMessageGuestChat>();
	const auto self = item->history()->session().user();
	if (!guestChat
		|| !guestChat->visitor
		|| (guestChat->visitor->id != self->id)) {
		return nullptr;
	}
	const auto bot = item->from()->asUser();
	return (bot
		&& bot->isBot()
		&& bot->botInfo
		&& bot->botInfo->supportsGuestChat) ? bot : nullptr;
}

[[nodiscard]] bool IsSmallMegagroup(not_null<ChannelData*> megagroup) {
	return megagroup->membersCountKnown()
		&& (megagroup->membersCount()
			<= megagroup->session().serverConfig().chatSizeMax);
}

[[nodiscard]] std::unique_ptr<Data::Draft> CloneDraftForThread(
		const Data::Draft &from,
		MsgId topicRootId,
		PeerId monoforumPeerId,
		bool suggestAllowed) {
	auto reply = from.reply;
	reply.topicRootId = topicRootId;
	reply.monoforumPeerId = monoforumPeerId;
	auto result = std::make_unique<Data::Draft>(
		from.textWithTags,
		reply,
		suggestAllowed ? from.suggest : SuggestOptions(),
		from.cursor,
		from.webpage);
	result->richMessage = from.richMessage;
	result->richMessageSummary = from.richMessageSummary;
	return result;
}

void CopyDraftForThread(
		not_null<Data::Draft*> to,
		const Data::Draft &from,
		MsgId topicRootId,
		PeerId monoforumPeerId,
		bool suggestAllowed) {
	if (to->textWithTags != from.textWithTags) {
		to->aiApplied = false;
	}
	to->textWithTags = from.textWithTags;
	to->reply = from.reply;
	to->reply.topicRootId = topicRootId;
	to->reply.monoforumPeerId = monoforumPeerId;
	to->suggest = suggestAllowed ? from.suggest : SuggestOptions();
	to->cursor = from.cursor;
	to->webpage = from.webpage;
	to->richMessage = from.richMessage;
	to->richMessageSummary = from.richMessageSummary;
}

} // namespace

History::History(not_null<Data::Session*> owner, PeerId peerId)
: Thread(owner, Type::History)
, peer(owner->peer(peerId))
, _delegateMixin(HistoryInner::DelegateMixin())
, _chatListNameSortKey(TextUtilities::NameSortKey(peer->name()))
, _sendActionPainter(this) {
	Thread::setMuted(owner->notifySettings().isMuted(peer));

	if (const auto user = peer->asUser()) {
		if (user->isBot()) {
			_outboxReadBefore = std::numeric_limits<MsgId>::max();
		}
	}
	updateCommunityRegistration();
}

History::~History() = default;

void History::clearLastKeyboard() {
	if (lastKeyboardId) {
		if (lastKeyboardId == lastKeyboardHiddenId) {
			lastKeyboardHiddenId = 0;
		}
		lastKeyboardId = 0;
		session().changes().historyUpdated(this, UpdateFlag::BotKeyboard);
	}
	lastKeyboardInited = true;
	lastKeyboardFrom = 0;
}

void History::setLastKeyboard(MsgId id, PeerId from) {
	lastKeyboardInited = true;
	lastKeyboardId = id;
	lastKeyboardFrom = from;
	lastKeyboardUsed = false;
	session().changes().historyUpdated(this, UpdateFlag::BotKeyboard);
}

int History::height() const {
	return _height;
}

bool History::hasPendingResizedItems() const {
	return _flags & Flag::HasPendingResizedItems;
}

void History::setHasPendingResizedItems() {
	_flags |= Flag::HasPendingResizedItems;
}

void History::itemRemoved(not_null<HistoryItem*> item) {
	if (const auto hint = _topMessageHint.get()) {
		hint->itemRemoved(item);
	}
	if (item == _joinedMessage) {
		_joinedMessage = nullptr;
	} else if (item == _newPeerNameChange) {
		_newPeerNameChange = nullptr;
	} else if (item == _newPeerPhotoChange) {
		_newPeerPhotoChange = nullptr;
	}
	item->removeMainView();
	if (_lastServerMessage == item) {
		_lastServerMessage = std::nullopt;
	}
	if (lastMessage() == item) {
		_lastMessage = std::nullopt;
		if (loadedAtBottom()) {
			if (const auto last = lastAvailableMessage()) {
				setLastMessage(last);
			}
		}
	}
	checkChatListMessageRemoved(item);
	itemVanished(item);
	if (IsClientMsgId(item->id)) {
		unregisterClientSideMessage(item);
	}
	if (const auto topic = item->topic()) {
		topic->applyItemRemoved(item->id);
	}
	if (const auto sublist = item->savedSublist()) {
		sublist->applyItemRemoved(item->id);
	}
	if (const auto streamed = _streamedDrafts.get()) {
		streamed->applyItemRemoved(item);
	}
	if (const auto chat = peer->asChat()) {
		if (const auto to = chat->getMigrateToChannel()) {
			if (const auto history = owner().historyLoaded(to)) {
				history->checkChatListMessageRemoved(item);
			}
		}
	}
}

void History::checkChatListMessageRemoved(not_null<HistoryItem*> item) {
	if (chatListMessage() != item) {
		return;
	}
	setChatListMessageUnknown();
	refreshChatListMessage();
}

void History::itemVanished(not_null<HistoryItem*> item) {
	if (const auto thread = item->maybeNotificationThread()) {
		thread->removeNotification(item);
	}
	if (lastKeyboardId == item->id) {
		clearLastKeyboard();
	}
	if (!_unreadCountSuppressed
		&& (!item->out() || item->isPost())
		&& item->unread(this)
		&& unreadCount() > 0) {
		setUnreadCount(unreadCount() - 1, item->id);
	}
	if (const auto media = item->media()) {
		if (media->gift()) {
			using GiftAction = Data::GiftUpdate::Action;
			owner().notifyGiftUpdate({
				.id = Data::SavedStarGiftId::User(item->id),
				.action = GiftAction::Delete,
			});
		}
	}
}

void History::takeLocalDraft(not_null<History*> from) {
	const auto topicRootId = MsgId(0);
	const auto monoforumPeerId = PeerId(0);
	const auto i = from->_drafts.find(
		Data::DraftKey::Local(topicRootId, monoforumPeerId));
	if (i == end(from->_drafts)) {
		return;
	}
	auto &draft = i->second;
	if (!draft->textWithTags.text.isEmpty()
		&& !_drafts.contains(
			Data::DraftKey::Local(topicRootId, monoforumPeerId))) {
		// Edit and reply to drafts can't migrate.
		// Cloud drafts do not migrate automatically.
		draft->reply = FullReplyTo();
		setLocalDraft(std::move(draft));
	}
	from->clearLocalDraft(topicRootId, monoforumPeerId);
	session().api().saveDraftToCloudDelayed(from);
}

void History::createLocalDraftFromCloud(
		MsgId topicRootId,
		PeerId monoforumPeerId) {
	const auto draft = cloudDraft(topicRootId, monoforumPeerId);
	if (!draft) {
		clearLocalDraft(topicRootId, monoforumPeerId);
		return;
	} else if (Data::DraftIsNull(draft) || !draft->date) {
		return;
	} else if (draft->hasRichMessage()) {
		return;
	}

	auto existing = localDraft(topicRootId, monoforumPeerId);
	const auto suggestAllowed = suggestDraftAllowed();
	if (Data::DraftIsNull(existing)
		|| !existing->date
		|| draft->date >= existing->date) {
		if (!existing) {
			setLocalDraft(CloneDraftForThread(
				*draft,
				topicRootId,
				monoforumPeerId,
				suggestAllowed));
			existing = localDraft(topicRootId, monoforumPeerId);
		} else if (existing != draft) {
			CopyDraftForThread(
				existing,
				*draft,
				topicRootId,
				monoforumPeerId,
				suggestAllowed);
		}
		existing->date = draft->date;
	}
}

Data::Draft *History::draft(Data::DraftKey key) const {
	if (!key) {
		return nullptr;
	}
	const auto i = _drafts.find(key);
	return (i != _drafts.end()) ? i->second.get() : nullptr;
}

void History::setDraft(
		Data::DraftKey key,
		std::unique_ptr<Data::Draft> &&draft) {
	if (!key) {
		return;
	}
	const auto cloudThread = key.isCloud()
		? threadFor(key.topicRootId(), key.monoforumPeerId())
		: nullptr;
	if (cloudThread) {
		cloudThread->cloudDraftTextCache().clear();
	}
	if (draft) {
		_drafts[key] = std::move(draft);
	} else if (_drafts.remove(key) && cloudThread) {
		cloudThread->updateChatListSortPosition();
	}
}

const Data::HistoryDrafts &History::draftsMap() const {
	return _drafts;
}

void History::setDraftsMap(Data::HistoryDrafts &&map) {
	for (auto &[key, draft] : _drafts) {
		map[key] = std::move(draft);
	}
	_drafts = std::move(map);
}

void History::clearDraft(Data::DraftKey key) {
	setDraft(key, nullptr);
}

void History::clearDrafts() {
	for (auto &[key, draft] : base::take(_drafts)) {
		const auto cloudThread = key.isCloud()
			? threadFor(key.topicRootId(), key.monoforumPeerId())
			: nullptr;
		if (cloudThread) {
			cloudThread->cloudDraftTextCache().clear();
			cloudThread->updateChatListSortPosition();
		}
	}
}

Data::Draft *History::createCloudDraft(
		MsgId topicRootId,
		PeerId monoforumPeerId,
		const Data::Draft *fromDraft) {
	if (Data::DraftIsNull(fromDraft)) {
		setCloudDraft(std::make_unique<Data::Draft>(
			TextWithTags(),
			FullReplyTo{
				.topicRootId = topicRootId,
				.monoforumPeerId = monoforumPeerId,
			},
			SuggestOptions(),
			MessageCursor(),
			Data::WebPageDraft()));
		cloudDraft(topicRootId, monoforumPeerId)->date = TimeId(0);
	} else {
		auto existing = cloudDraft(topicRootId, monoforumPeerId);
		const auto suggestAllowed = suggestDraftAllowed();
		if (!existing) {
			setCloudDraft(CloneDraftForThread(
				*fromDraft,
				topicRootId,
				monoforumPeerId,
				suggestAllowed));
			existing = cloudDraft(topicRootId, monoforumPeerId);
		} else if (existing != fromDraft) {
			CopyDraftForThread(
				existing,
				*fromDraft,
				topicRootId,
				monoforumPeerId,
				suggestAllowed);
		}
		existing->date = base::unixtime::now();
		existing->reply.topicRootId = topicRootId;
		existing->reply.monoforumPeerId = monoforumPeerId;
		if (!suggestAllowed) {
			existing->suggest = SuggestOptions();
		}
	}

	if (const auto thread = threadFor(topicRootId, monoforumPeerId)) {
		thread->cloudDraftTextCache().clear();
		thread->updateChatListSortPosition();
	}

	return cloudDraft(topicRootId, monoforumPeerId);
}

bool History::skipCloudDraftUpdate(
		MsgId topicRootId,
		PeerId monoforumPeerId,
		TimeId date) const {
	if (Iv::Editor::IsComposeBoxOpen(
			&session(),
			peer->id,
			topicRootId,
			monoforumPeerId)) {
		return true;
	}
	const auto key = Data::DraftKey::Local(topicRootId, monoforumPeerId);
	const auto i = _acceptCloudDraftsAfter.find(key);
	return _savingCloudDraftRequests.contains(key)
		|| (i != _acceptCloudDraftsAfter.end() && date < i->second);
}

void History::startSavingCloudDraft(
		MsgId topicRootId,
		PeerId monoforumPeerId) {
	const auto key = Data::DraftKey::Local(topicRootId, monoforumPeerId);
	++_savingCloudDraftRequests[key];
	if (const auto batch = owner().histories().collectingPaidSend(peer->id)) {
		batch->onCancel([=] {
			finishSavingCloudDraft(topicRootId, monoforumPeerId, 0);
		});
	}
}

void History::finishSavingCloudDraft(
		MsgId topicRootId,
		PeerId monoforumPeerId,
		TimeId savedAt) {
	const auto key = Data::DraftKey::Local(topicRootId, monoforumPeerId);
	const auto i = _savingCloudDraftRequests.find(key);
	if (i != _savingCloudDraftRequests.end()) {
		if (--i->second <= 0) {
			_savingCloudDraftRequests.erase(i);
		}
	}
	auto &after = _acceptCloudDraftsAfter[key];
	after = std::max(after, savedAt + kSkipCloudDraftsFor);
}

void History::applyCloudDraft(MsgId topicRootId, PeerId monoforumPeerId) {
	if (!topicRootId && session().supportMode()) {
		updateChatListEntry();
		session().supportHelper().cloudDraftChanged(this);
	} else {
		createLocalDraftFromCloud(topicRootId, monoforumPeerId);
		if (const auto thread = threadFor(topicRootId, monoforumPeerId)) {
			thread->updateChatListSortPosition();
			if (topicRootId) {
				session().changes().topicUpdated(
					thread->asTopic(),
					Data::TopicUpdate::Flag::CloudDraft);
			} else if (monoforumPeerId) {
				session().changes().sublistUpdated(
					thread->asSublist(),
					Data::SublistUpdate::Flag::CloudDraft);
			} else {
				session().changes().historyUpdated(
					this,
					UpdateFlag::CloudDraft);
			}
		}
	}
}

void History::draftSavedToCloud(MsgId topicRootId, PeerId monoforumPeerId) {
	if (const auto thread = threadFor(topicRootId, monoforumPeerId)) {
		thread->updateChatListEntry();
	}
	session().local().writeDrafts(this);
}

const Data::ForwardDraft &History::forwardDraft(
		MsgId topicRootId,
		PeerId monoforumPeerId) const {
	const auto key = Data::DraftKey::Local(topicRootId, monoforumPeerId);
	static const auto kEmpty = Data::ForwardDraft();
	const auto i = _forwardDrafts.find(key);
	return (i != end(_forwardDrafts)) ? i->second : kEmpty;
}

Data::ResolvedForwardDraft History::resolveForwardDraft(
		const Data::ForwardDraft &draft) const {
	return Data::ResolvedForwardDraft{
		.items = owner().idsToItems(draft.ids),
		.options = draft.options,
	};
}

Data::ResolvedForwardDraft History::resolveForwardDraft(
		MsgId topicRootId,
		PeerId monoforumPeerId) {
	const auto &draft = forwardDraft(topicRootId, monoforumPeerId);
	auto result = resolveForwardDraft(draft);
	if (result.items.size() != draft.ids.size()) {
		setForwardDraft(topicRootId, monoforumPeerId, {
			.ids = owner().itemsToIds(result.items),
			.options = result.options,
		});
	}
	return result;
}

void History::setForwardDraft(
		MsgId topicRootId,
		PeerId monoforumPeerId,
		Data::ForwardDraft &&draft) {
	auto changed = false;
	const auto key = Data::DraftKey::Local(topicRootId, monoforumPeerId);
	if (draft.ids.empty()) {
		changed = _forwardDrafts.remove(key);
	} else {
		auto &now = _forwardDrafts[key];
		if (now != draft) {
			now = std::move(draft);
			changed = true;
		}
	}
	if (changed) {
		if (const auto thread = threadFor(topicRootId, monoforumPeerId)) {
			session().changes().entryUpdated(
				thread,
				Data::EntryUpdate::Flag::ForwardDraft);
		}
	}
}

Data::ComposeStash *History::composeStash(Data::DraftKey key) const {
	const auto i = _composeStashes.find(key);
	return (i != end(_composeStashes)) ? i->second.get() : nullptr;
}

void History::setComposeStash(
		Data::DraftKey key,
		std::unique_ptr<Data::ComposeStash> stash) {
	if (!key) {
		return;
	} else if (stash) {
		_composeStashes[key] = std::move(stash);
	} else if (!_composeStashes.remove(key)) {
		return;
	}
	session().changes().historyUpdated(
		this,
		Data::HistoryUpdate::Flag::ComposeStash);
}

std::unique_ptr<Data::ComposeStash> History::takeComposeStash(
		Data::DraftKey key) {
	const auto i = _composeStashes.find(key);
	if (i == end(_composeStashes)) {
		return nullptr;
	}
	auto result = std::move(i->second);
	_composeStashes.erase(i);
	session().changes().historyUpdated(
		this,
		Data::HistoryUpdate::Flag::ComposeStash);
	return result;
}

not_null<HistoryItem*> History::createItem(
		MsgId id,
		const MTPMessage &message,
		MessageFlags localFlags,
		bool detachExistingItem,
		bool newMessage) {
	owner().fillMessagePeers(peer->id, message);
	if (const auto result = owner().message(peer, id)) {
		if (detachExistingItem) {
			result->removeMainView(Data::ViewRemovalReason::Detached);
		}
		if (result->needsUpdateForVideoQualities(message)) {
			owner().updateEditedMessage(message);
		}
		return result;
	}
	const auto result = message.match([&](const auto &data) {
		return makeMessage(id, data, localFlags);
	});
	if (newMessage && result->out() && result->isRegular()) {
		session().topPeers().increment(peer, result->date());
		if (result->starsPaid()) {
			session().credits().load(true);
		}
	}
	if (newMessage && !result->out() && result->isRegular()) {
		if (const auto bot = GuestChatBotForCurrentUser(result)) {
			session().topGuestChatBots().increment(bot, result->date());
		}
	}
	return result;
}

std::vector<not_null<HistoryItem*>> History::createItems(
		const QVector<MTPMessage> &data) {
	auto result = std::vector<not_null<HistoryItem*>>();
	result.reserve(data.size());
	const auto localFlags = MessageFlags();
	const auto detachExistingItem = true;
	for (auto i = data.cend(), e = data.cbegin(); i != e;) {
		const auto &data = *--i;
		const auto id = IdFromMessage(data);
		if ((id.bare == 1) && (data.type() == mtpc_messageEmpty)) {
			// The first message of channels should be a service message
			// about its creation. But if channel auto-cleaning is enabled,
			// the first message comes empty and is displayed incorrectly.
			continue;
		}
		result.emplace_back(createItem(
			id,
			data,
			localFlags,
			detachExistingItem));
	}
	return result;
}

not_null<HistoryItem*> History::addNewMessage(
		MsgId id,
		const MTPMessage &message,
		MessageFlags localFlags,
		NewMessageType type) {
	const auto newMessage = (type == NewMessageType::Unread);
	if (newMessage && isMessageDeleted(id)) {
		const auto &updates = session().updates();
		LOG(("Deleted message re-added. "
			"Peer ID: %1, Message ID: %2, Source: %3.")
			.arg(peer->id.value & PeerId::kChatTypeMask)
			.arg(id.bare)
			.arg(updates.handlingChannelDifference()
				? u"channelDifference"_q
				: updates.requestingDifference()
				? u"commonDifference"_q
				: u"globalUpdate"_q));
	}
	const auto detachExisting = newMessage;
	const auto item = createItem(
		id,
		message,
		localFlags,
		detachExisting,
		newMessage);
	if (type == NewMessageType::Existing || item->mainView()) {
		return item;
	}
	if (newMessage && item->isHistoryEntry()) {
		applyMessageChanges(item, message);
	}
	return addNewItem(item, newMessage);
}

not_null<HistoryItem*> History::insertItem(
		std::unique_ptr<HistoryItem> item) {
	Expects(item != nullptr);

	const auto &[i, ok] = _items.insert(std::move(item));

	const auto result = i->get();
	owner().registerMessage(result);

	Ensures(ok);
	return result;
}

void History::destroyMessage(not_null<HistoryItem*> item) {
	Expects(item->isHistoryEntry() || !item->mainView());

	const auto wasLastKeyboard = (item->id == lastKeyboardId);
	if (item->isHistoryEntry()) {
		// All this must be done for all items manually in History::clear()!
		item->destroyHistoryEntry();
		if (item->isRegular()) {
			if (const auto messages = _messages.get()) {
				messages->removeOne(item->id);
			}
			item->removeFromSharedMediaIndex();
		}
		itemRemoved(item);
	}
	if (item->isSending()) {
		session().api().cancelLocalItem(item);
	}

	const auto documentToCancel = [&] {
		const auto media = item->isAdminLogEntry()
			? nullptr
			: item->media();
		return media ? media->document() : nullptr;
	}();

	owner().unregisterMessage(item);
	if (CanHoldItemNotification(item)) {
		Core::App().notifications().clearFromItem(item);
	}

	auto hack = std::unique_ptr<HistoryItem>(item.get());
	const auto i = _items.find(hack);
	hack.release();

	Assert(i != end(_items));
	_items.erase(i);

	if (documentToCancel) {
		session().data().documentMessageRemoved(documentToCancel);
	}
	if (wasLastKeyboard) {
		reinitLastKeyboard();
	}
}

void History::destroyMessagesByDates(TimeId minDate, TimeId maxDate) {
	Tgw::ClearDatesStorage(this, minDate, maxDate);
	auto toDestroy = std::vector<not_null<HistoryItem*>>();
	toDestroy.reserve(_items.size());
	for (const auto &message : _items) {
		if (message->isRegular()
			&& message->date() > minDate
			&& message->date() < maxDate) {
			toDestroy.push_back(message.get());
		}
	}
	if (!toDestroy.empty()) {
		owner().notifyItemsAboutToBeDestroyed(toDestroy);
	}
	for (const auto &item : toDestroy) {
		item->destroy();
	}
}

void History::destroyMessagesByTopic(MsgId topicRootId) {
	auto toDestroy = std::vector<not_null<HistoryItem*>>();
	toDestroy.reserve(_items.size());
	for (const auto &message : _items) {
		if (message->topicRootId() == topicRootId) {
			toDestroy.push_back(message.get());
		}
	}
	if (!toDestroy.empty()) {
		owner().notifyItemsAboutToBeDestroyed(toDestroy);
	}
	for (const auto &item : toDestroy) {
		item->destroy();
	}
}

void History::destroyMessagesBySublist(
		not_null<PeerData*> sublistPeer,
		MsgId tillId) {
	auto toDestroy = std::vector<not_null<HistoryItem*>>();
	toDestroy.reserve(_items.size());
	const auto peerId = sublistPeer->id;
	for (const auto &message : _items) {
		if (message->sublistPeerId() == peerId
			&& (!tillId || (message->isRegular() && message->id <= tillId))) {
			toDestroy.push_back(message.get());
		}
	}
	if (!toDestroy.empty()) {
		owner().notifyItemsAboutToBeDestroyed(toDestroy);
	}
	for (const auto &item : toDestroy) {
		item->destroy();
	}
}

void History::unpinMessagesFor(MsgId topicRootId, PeerId monoforumPeerId) {
	if (topicRootId) {
		session().storage().remove(
			Storage::SharedMediaRemoveAll(
				peer->id,
				topicRootId,
				Storage::SharedMediaType::Pinned));
		if (const auto topic = peer->forumTopicFor(topicRootId)) {
			topic->setHasPinnedMessages(false);
		}
		for (const auto &item : _items) {
			if (item->isPinned() && item->topicRootId() == topicRootId) {
				item->setIsPinned(false);
			}
		}
	} else if (monoforumPeerId) {
		session().storage().remove(
			Storage::SharedMediaRemoveAll(
				peer->id,
				monoforumPeerId,
				Storage::SharedMediaType::Pinned));
		if (const auto sublist = peer->monoforumSublistFor(
				monoforumPeerId)) {
			sublist->setHasPinnedMessages(false);
		}
		for (const auto &item : _items) {
			if (item->isPinned()
				&& item->sublistPeerId() == monoforumPeerId) {
				item->setIsPinned(false);
			}
		}
	} else {
		if (const auto channel = peer->asChannel()) {
			channel->updatePinnedMsgIdHint(MsgId(0));
		}
		session().storage().remove(
			Storage::SharedMediaRemoveAll(
				peer->id,
				Storage::SharedMediaType::Pinned));
		setHasPinnedMessages(false);
		if (const auto forum = peer->forum()) {
			forum->enumerateTopics([](not_null<Data::ForumTopic*> topic) {
				topic->setHasPinnedMessages(false);
			});
		}
		for (const auto &item : _items) {
			if (item->isPinned()) {
				item->setIsPinned(false);
			}
		}
	}
}

not_null<HistoryItem*> History::addNewItem(
		not_null<HistoryItem*> item,
		bool unread) {
	if (item->isScheduled()) {
		session().scheduledMessages().appendSending(item);
		return item;
	} else if (item->isBusinessShortcut()) {
		owner().shortcutMessages().appendSending(item);
		return item;
	} else if (!item->isHistoryEntry()) {
		return item;
	}

	// In case we've loaded a new 'last' message
	// and it is not in blocks and we think that
	// we have all the messages till the bottom
	// we should unload known history or mark
	// currently loaded slice as not reaching bottom.
	const auto shouldMarkBottomNotLoaded = loadedAtBottom()
		&& !unread
		&& !isEmpty();
	if (shouldMarkBottomNotLoaded) {
		setNotLoadedAtBottom();
	}

	if (!loadedAtBottom() || peer->migrateTo()) {
		const auto last = lastServerMessage();
		const auto late = unread
			&& item->isRegular()
			&& last
			&& (last->id > item->id);
		if (!late) {
			setLastMessage(item);
		}
		if (unread) {
			const auto type = item->out()
				? NewAddType::Outgoing
				: NewAddType::RegularIncoming;
			newItemAdded(item, type);
		}
	} else {
		addNewToBack(item, unread);
		checkForLoadedAtTop(item);
	}

	if (const auto sublist = item->savedSublist()) {
		sublist->applyMaybeLast(item);
	}

	return item;
}

void History::checkForLoadedAtTop(not_null<HistoryItem*> added) {
	if (peer->isChat()) {
		if (added->isGroupEssential() && !added->isGroupMigrate()) {
			// We added the first message about group creation.
			_loadedAtTop = true;
			addEdgesToSharedMedia();
		}
	} else if (peer->isChannel()) {
		if (added->id == 1) {
			_loadedAtTop = true;
			checkLocalMessages();
			addEdgesToSharedMedia();
		}
	}
}

not_null<HistoryItem*> History::addNewLocalMessage(
		HistoryItemCommonFields &&fields,
		const TextWithEntities &text,
		const MTPMessageMedia &media) {
	return addNewItem(
		makeMessage(WithLocalFlag(std::move(fields)), text, media),
		true);
}

not_null<HistoryItem*> History::addNewLocalMessage(
		HistoryItemCommonFields &&fields,
		not_null<HistoryItem*> forwardOriginal) {
	return addNewItem(
		makeMessage(WithLocalFlag(std::move(fields)), forwardOriginal),
		true);
}

not_null<HistoryItem*> History::addNewLocalMessage(
		HistoryItemCommonFields &&fields,
		not_null<DocumentData*> document,
		const TextWithEntities &caption) {
	return addNewItem(
		makeMessage(WithLocalFlag(std::move(fields)), document, caption),
		true);
}

not_null<HistoryItem*> History::addNewLocalMessage(
		HistoryItemCommonFields &&fields,
		not_null<PhotoData*> photo,
		const TextWithEntities &caption) {
	return addNewItem(
		makeMessage(WithLocalFlag(std::move(fields)), photo, caption),
		true);
}

not_null<HistoryItem*> History::addNewLocalMessage(
		HistoryItemCommonFields &&fields,
		not_null<GameData*> game) {
	return addNewItem(
		makeMessage(WithLocalFlag(std::move(fields)), game),
		true);
}

not_null<HistoryItem*> History::addNewLocalMessage(
		not_null<HistoryItem*> item) {
	Expects(item->history() == this);
	Expects(item->isLocal());

	return addNewItem(item, true);
}

not_null<HistoryItem*> History::addSponsoredMessage(
		MsgId id,
		Data::SponsoredFrom from,
		const TextWithEntities &textWithEntities) {
	return addNewItem(
		makeMessage(id, from, textWithEntities, nullptr),
		true);
}

void History::clearUnreadMentionsFor(MsgId topicRootId) {
	const auto forum = peer->forum();
	if (!topicRootId) {
		if (forum) {
			forum->clearAllUnreadMentions();
		}
		unreadMentions().clear();
		return;
	} else if (forum) {
		if (const auto topic = forum->topicFor(topicRootId)) {
			topic->unreadMentions().clear();
		}
	}
	const auto &ids = unreadMentionsIds();
	if (ids.empty()) {
		return;
	}
	const auto owner = &this->owner();
	const auto peerId = peer->id;
	auto items = base::flat_set<MsgId>();
	items.reserve(ids.size());
	for (const auto &id : ids) {
		if (const auto item = owner->message(peerId, id)) {
			if (item->topicRootId() == topicRootId) {
				items.emplace(id);
			}
		}
	}
	for (const auto &id : items) {
		unreadMentions().erase(id);
	}
}

void History::clearUnreadReactionsFor(
		MsgId topicRootId,
		Data::SavedSublist *sublist) {
	const auto forum = peer->forum();
	const auto monoforum = peer->monoforum();
	const auto sublistPeerId = sublist ? sublist->sublistPeer()->id : 0;
	if ((!topicRootId && !sublist)
		|| (!topicRootId && forum)
		|| (!sublist && monoforum)) {
		if (forum) {
			forum->clearAllUnreadReactions();
		} else if (monoforum) {
			monoforum->clearAllUnreadReactions();
		}
		unreadReactions().clear();
		return;
	} else if (forum) {
		if (const auto topic = forum->topicFor(topicRootId)) {
			topic->unreadReactions().clear();
		}
	} else if (monoforum) {
		sublist->unreadReactions().clear();
	}
	const auto &ids = unreadReactionsIds();
	if (ids.empty()) {
		return;
	}
	const auto owner = &this->owner();
	const auto peerId = peer->id;
	auto items = base::flat_set<MsgId>();
	items.reserve(ids.size());
	for (const auto &id : ids) {
		if (const auto item = owner->message(peerId, id)) {
			if ((topicRootId && item->topicRootId() == topicRootId)
				|| (sublist && item->sublistPeerId() == sublistPeerId)) {
				items.emplace(id);
			}
		}
	}
	for (const auto &id : items) {
		unreadReactions().erase(id);
	}
}

void History::setUnreadPollVotesCount(int count) {
	if (_unreadPollVotesCount == count) {
		return;
	}
	const auto notifier = unreadStateChangeNotifier(
		useMyUnreadInParent());
	_unreadPollVotesCount = count;
}

void History::clearUnreadPollVotesFor(MsgId topicRootId) {
	const auto forum = peer->forum();
	if (!topicRootId) {
		if (forum) {
			forum->clearAllUnreadPollVotes();
		}
		unreadPollVotes().clear();
		return;
	} else if (forum) {
		if (const auto topic = forum->topicFor(topicRootId)) {
			topic->unreadPollVotes().clear();
		}
	}
	const auto &ids = unreadPollVotesIds();
	if (ids.empty()) {
		return;
	}
	const auto owner = &this->owner();
	const auto peerId = peer->id;
	auto items = base::flat_set<MsgId>();
	items.reserve(ids.size());
	for (const auto &id : ids) {
		if (const auto item = owner->message(peerId, id)) {
			if (item->topicRootId() == topicRootId) {
				items.emplace(id);
			}
		}
	}
	for (const auto &id : items) {
		unreadPollVotes().erase(id);
	}
}

not_null<HistoryItem*> History::addNewToBack(
		not_null<HistoryItem*> item,
		bool unread) {
	Expects(!isBuildingFrontBlock());

	addItemToBlock(item);

	if (!unread && item->isRegular()) {
		const auto from = loadedAtTop() ? 0 : minMsgId();
		const auto till = loadedAtBottom() ? ServerMaxMsgId : maxMsgId();
		if (_messages) {
			_messages->addExisting(item->id, { from, till });
		}
		if (const auto types = item->sharedMediaTypes()) {
			auto &storage = session().storage();
			storage.add(Storage::SharedMediaAddExisting(
				peer->id,
				MsgId(0), // topicRootId
				PeerId(0), // monoforumPeerId
				types,
				item->id,
				{ from, till }));
			const auto pinned = types.test(Storage::SharedMediaType::Pinned);
			if (pinned) {
				setHasPinnedMessages(true);
			}
			if (const auto topic = item->topic()) {
				storage.add(Storage::SharedMediaAddExisting(
					peer->id,
					topic->rootId(),
					PeerId(), // monoforumPeerId
					types,
					item->id,
					{ item->id, item->id}));
				if (pinned) {
					topic->setHasPinnedMessages(true);
				}
			}
			if (const auto sublist = item->savedSublist()) {
				storage.add(Storage::SharedMediaAddExisting(
					peer->id,
					MsgId(), // topicRootId
					item->sublistPeerId(),
					types,
					item->id,
					{ item->id, item->id }));
				if (pinned) {
					sublist->setHasPinnedMessages(true);
				}
			}
		}
	}
	const auto from = item->from();
	const auto guestMessage = item->Has<HistoryMessageGuestChat>();
	if (const auto user = guestMessage ? nullptr : from->asUser()) {
		const auto lastAuthors = [&]() -> std::deque<not_null<UserData*>>* {
			if (auto chat = peer->asChat()) {
				return &chat->lastAuthors;
			} else if (auto channel = peer->asMegagroup()) {
				return channel->canViewMembers()
					? &channel->mgInfo->lastParticipants
					: nullptr;
			}
			return nullptr;
		}();
		if (const auto megagroup = peer->asMegagroup()) {
			if (user->isBot()) {
				const auto mgInfo = megagroup->mgInfo.get();
				Assert(mgInfo != nullptr);
				mgInfo->bots.insert(user);
				if (mgInfo->botStatus == Data::BotStatus::NoBots) {
					mgInfo->botStatus = Data::BotStatus::HasBots;
				}
			}
		}
		if (lastAuthors) {
			const auto prev = ranges::find(
				*lastAuthors,
				user,
				[](not_null<UserData*> user) { return user.get(); });
			const auto found = (prev != lastAuthors->end());
			const auto megagroup = peer->asMegagroup();
			const auto full = megagroup
				&& IsSmallMegagroup(megagroup)
				&& (int(lastAuthors->size()) >= megagroup->membersCount());
			// An author absent from a full list may not be a member.
			if (found || !full) {
				if (found) {
					// nothing is outdated if just reordering
					lastAuthors->erase(prev);
				}
				lastAuthors->push_front(user);
				if (megagroup) {
					session().changes().peerUpdated(
						peer,
						Data::PeerUpdate::Flag::Members);
					owner().addNewMegagroupParticipant(megagroup, user);
				}
			}
		}
	}
	applyReplyKeyboard(item);

	setLastMessage(item);
	if (unread) {
		const auto type = item->out()
			? NewAddType::Outgoing
			: NewAddType::RegularIncoming;
		newItemAdded(item, type);
	}

	owner().notifyHistoryChangeDelayed(this);
	return item;
}

void History::applyReplyKeyboard(not_null<HistoryItem*> item) {
	if (!item->definesReplyKeyboard()) {
		return;
	}
	const auto markupFlags = item->replyKeyboardFlags();
	if ((markupFlags & ReplyMarkupFlag::Selective) && !item->mentionsMe()) {
		return;
	}
	const auto from = item->from();
	const auto markupSenders = [&]() -> base::flat_set<not_null<PeerData*>>* {
		if (const auto chat = peer->asChat()) {
			return &chat->markupSenders;
		} else if (const auto channel = peer->asMegagroup()) {
			return &channel->mgInfo->markupSenders;
		}
		return nullptr;
	}();
	if (markupSenders) {
		markupSenders->insert(from);
	}
	if (markupFlags & ReplyMarkupFlag::None) {
		// None markup means replyKeyboardHide.
		if (lastKeyboardFrom == from->id
			|| (!lastKeyboardInited
				&& !peer->isChat()
				&& !peer->isMegagroup()
				&& !item->out())) {
			clearLastKeyboard();
		}
	} else {
		bool botNotInChat = false;
		if (peer->isChat()) {
			botNotInChat = from->isUser()
				&& (!peer->asChat()->participants.empty()
					|| !Data::CanSendAnything(peer))
				&& !peer->asChat()->participants.contains(
					from->asUser());
		} else if (peer->isMegagroup()) {
			botNotInChat = from->isUser()
				&& (peer->asChannel()->mgInfo->botStatus != Data::BotStatus::Unknown
					|| !Data::CanSendAnything(peer))
				&& !peer->asChannel()->mgInfo->bots.contains(
					from->asUser());
		}
		if (botNotInChat) {
			clearLastKeyboard();
		} else {
			setLastKeyboard(item->id, from->id);
		}
	}
}

void History::applyMessageChanges(
		not_null<HistoryItem*> item,
		const MTPMessage &data) {
	if (data.type() == mtpc_messageService) {
		applyServiceChanges(item, data.c_messageService());
	}
	owner().stickers().checkSavedGif(item);
	session().changes().messageUpdated(
		item,
		Data::MessageUpdate::Flag::NewAdded);
}

void History::applyServiceChanges(
		not_null<HistoryItem*> item,
		const MTPDmessageService &data) {
	const auto replyTo = data.vreply_to();
	const auto processJoinedUser = [&](
			not_null<ChannelData*> megagroup,
			not_null<MegagroupInfo*> mgInfo,
			not_null<UserData*> user) {
		if (!base::contains(mgInfo->lastParticipants, user)
			&& megagroup->canViewMembers()) {
			// A count that arrived first already includes this join.
			if (IsSmallMegagroup(megagroup)
				&& (int(mgInfo->lastParticipants.size())
					== megagroup->membersCount())) {
				megagroup->setMembersCount(megagroup->membersCount() + 1);
			}
			mgInfo->lastParticipants.push_front(user);
			session().changes().peerUpdated(
				peer,
				Data::PeerUpdate::Flag::Members);
			owner().addNewMegagroupParticipant(megagroup, user);
		}
		if (user->isBot()) {
			mgInfo->bots.insert(user);
			if (mgInfo->botStatus == Data::BotStatus::NoBots) {
				mgInfo->botStatus = Data::BotStatus::HasBots;
			}
		}
	};
	const auto processJoinedPeer = [&](not_null<PeerData*> joined) {
		if (const auto megagroup = peer->asMegagroup()) {
			const auto mgInfo = megagroup->mgInfo.get();
			Assert(mgInfo != nullptr);
			if (const auto user = joined->asUser()) {
				processJoinedUser(megagroup, mgInfo, user);
			}
		}
	};
	data.vaction().match([&](const MTPDmessageActionChatAddUser &data) {
		if (const auto megagroup = peer->asMegagroup()) {
			const auto mgInfo = megagroup->mgInfo.get();
			Assert(mgInfo != nullptr);
			for (const auto &userId : data.vusers().v) {
				if (const auto user = owner().userLoaded(userId.v)) {
					processJoinedUser(megagroup, mgInfo, user);
				}
			}
		}
	}, [&](const MTPDmessageActionChatJoinedByLink &data) {
		processJoinedPeer(item->from());
	}, [&](const MTPDmessageActionChatDeletePhoto &data) {
		if (const auto chat = peer->asChat()) {
			chat->setPhoto(MTP_chatPhotoEmpty());
		}
	}, [&](const MTPDmessageActionChatDeleteUser &data) {
		const auto uid = data.vuser_id().v;
		if (lastKeyboardFrom == peerFromUser(uid)) {
			clearLastKeyboard();
		}
		if (const auto megagroup = peer->asMegagroup()) {
			if (const auto user = owner().userLoaded(uid)) {
				const auto mgInfo = megagroup->mgInfo.get();
				Assert(mgInfo != nullptr);
				const auto i = ranges::find(
					mgInfo->lastParticipants,
					user,
					[](not_null<UserData*> user) { return user.get(); });
				if (i != mgInfo->lastParticipants.end()) {
					mgInfo->lastParticipants.erase(i);
					session().changes().peerUpdated(
						peer,
						Data::PeerUpdate::Flag::Members);
				}
				owner().removeMegagroupParticipant(megagroup, user);
				if (megagroup->membersCount() > 1) {
					megagroup->setMembersCount(
						megagroup->membersCount() - 1);
				} else {
					mgInfo->lastParticipantsStatus
						|= MegagroupInfo::LastParticipantsCountOutdated;
					mgInfo->lastParticipantsCount = 0;
				}
				if (mgInfo->lastAdmins.contains(user)) {
					mgInfo->lastAdmins.remove(user);
					if (megagroup->adminsCount() > 1) {
						megagroup->setAdminsCount(
							megagroup->adminsCount() - 1);
					}
					session().changes().peerUpdated(
						peer,
						Data::PeerUpdate::Flag::Admins);
				}
				mgInfo->bots.remove(user);
				if (mgInfo->bots.empty() && mgInfo->botStatus == Data::BotStatus::HasBots) {
					mgInfo->botStatus = Data::BotStatus::NoBots;
				}
			}
			Data::ChannelAdminChanges(megagroup).remove(uid);
		}
	}, [&](const MTPDmessageActionChatEditPhoto &data) {
		data.vphoto().match([&](const MTPDphoto &data) {
			using Flag = MTPDchatPhoto::Flag;
			const auto photo = owner().processPhoto(data);
			photo->peer = peer;
			const auto chatPhoto = MTP_chatPhoto(
				MTP_flags((photo->hasVideo() ? Flag::f_has_video : Flag(0))
					| (photo->inlineThumbnailBytes().isEmpty()
						? Flag(0)
						: Flag::f_stripped_thumb)),
				MTP_long(photo->id),
				MTP_bytes(photo->inlineThumbnailBytes()),
				data.vdc_id());
			if (const auto chat = peer->asChat()) {
				chat->setPhoto(chatPhoto);
			} else if (const auto channel = peer->asChannel()) {
				channel->setPhoto(chatPhoto);
			}
			peer->loadUserpic();
		}, [&](const MTPDphotoEmpty &data) {
			if (const auto chat = peer->asChat()) {
				chat->setPhoto(MTP_chatPhotoEmpty());
			} else if (const auto channel = peer->asChannel()) {
				channel->setPhoto(MTP_chatPhotoEmpty());
			}
		});
	}, [&](const MTPDmessageActionChatEditTitle &data) {
		if (const auto chat = peer->asChat()) {
			chat->setName(qs(data.vtitle()));
		}
	}, [&](const MTPDmessageActionChatMigrateTo &data) {
		if (const auto chat = peer->asChat()) {
			chat->addFlags(ChatDataFlag::Deactivated);
			if (const auto channel = owner().channelLoaded(
					data.vchannel_id().v)) {
				Data::ApplyMigration(chat, channel);
			}
		}
	}, [&](const MTPDmessageActionChannelMigrateFrom &data) {
		if (const auto channel = peer->asChannel()) {
			channel->addFlags(ChannelDataFlag::Megagroup);
			if (const auto chat = owner().chatLoaded(data.vchat_id().v)) {
				Data::ApplyMigration(chat, channel);
			}
		}
	}, [&](const MTPDmessageActionPinMessage &data) {
		if (replyTo) {
			replyTo->match([&](const MTPDmessageReplyHeader &data) {
				const auto id = data.vreply_to_msg_id().value_or_empty();
				const auto topicRootId = [&] {
					if (!peer->forum()) {
						return MsgId(0);
					} else if (const auto top = data.vreply_to_top_id()) {
						return MsgId(top->v);
					} else if (!data.is_forum_topic()) {
						return MsgId(Data::ForumTopic::kGeneralId);
					}
					return MsgId(0);
				}();
				const auto monoforumPeerId = item->sublistPeerId();
				Data::ApplyPinnedMessageId(
					peer,
					id,
					topicRootId,
					monoforumPeerId);
			}, [&](const MTPDmessageReplyStoryHeader &data) {
				LOG(("API Error: story reply in messageActionPinMessage."));
			});
		}
	}, [&](const MTPDmessageActionGroupCall &data) {
		if (const auto channel = peer->asChannel()) {
			channel->setGroupCall(data.vcall());
		} else if (const auto chat = peer->asChat()) {
			chat->setGroupCall(data.vcall());
		}
	}, [&](const MTPDmessageActionGroupCallScheduled &data) {
		if (const auto channel = peer->asChannel()) {
			channel->setGroupCall(data.vcall(), data.vschedule_date().v);
		} else if (const auto chat = peer->asChat()) {
			chat->setGroupCall(data.vcall(), data.vschedule_date().v);
		}
	}, [&](const MTPDmessageActionPaymentSent &data) {
		if (const auto payment = item->Get<HistoryServicePayment>()) {
			auto paid = std::optional<Payments::PaidInvoice>();
			if (const auto message = payment->msg) {
				if (const auto media = message->media()) {
					if (media->invoice()) {
						paid = Payments::CheckoutProcess::InvoicePaid(
							message);
					}
				}
			} else if (!payment->slug.isEmpty()) {
				using Payments::CheckoutProcess;
				paid = Payments::CheckoutProcess::InvoicePaid(
					&session(),
					payment->slug);
			}
			if (paid) {
				// Toast on a current active window.
				Ui::Toast::Show({
					.text = tr::lng_payments_success(
						tr::now,
						lt_amount,
						Ui::Text::Wrapped(payment->amount, EntityType::Bold),
						lt_title,
						tr::bold(paid->title),
						tr::marked),
					.textContext = Core::TextContext({
						.session = &session(),
					}),
				});
			}
		}
	}, [&](const MTPDmessageActionSetChatTheme &data) {
		data.vtheme().match([&](const MTPDchatTheme &data) {
			peer->setThemeToken(qs(data.vemoticon()));
		}, [&](const MTPDchatThemeUniqueGift &data) {
			peer->setThemeToken(
				owner().cloudThemes().processGiftThemeGetToken(data));
		});
	}, [&](const MTPDmessageActionSetChatWallPaper &data) {
		if (item->out() || data.is_for_both()) {
			peer->setWallPaper(
				Data::WallPaper::Create(&session(), data.vwallpaper()),
				!item->out() && data.is_for_both());
		}
	}, [&](const MTPDmessageActionChatJoinedByRequest &data) {
		processJoinedPeer(item->from());
	}, [&](const MTPDmessageActionChatJoinedViaCommunity &data) {
		processJoinedPeer(item->from());
	}, [&](const MTPDmessageActionTopicCreate &data) {
		if (const auto forum = peer->forum()) {
			forum->applyTopicAdded(
				item->id,
				qs(data.vtitle()),
				data.vicon_color().v,
				data.vicon_emoji_id().value_or(DocumentId()),
				item->from()->id,
				item->date(),
				item->out());
		}
	}, [&](const MTPDmessageActionTopicEdit &data) {
		if (const auto topic = item->topic()) {
			if (const auto &title = data.vtitle()) {
				topic->applyTitle(qs(*title));
			}
			if (const auto icon = data.vicon_emoji_id()) {
				topic->applyIconId(icon->v);
			}
			if (const auto closed = data.vclosed()) {
				topic->setClosed(mtpIsTrue(*closed));
			}
			if (const auto hidden = data.vhidden()) {
				topic->setHidden(mtpIsTrue(*hidden));
			}
		}
	}, [&](const MTPDmessageActionConferenceCall &data) {
		if (!data.is_active() && !data.is_missed() && !item->out()) {
			if (const auto user = item->history()->peer->asUser()) {
				Core::App().calls().showConferenceInvite(user, item->id);
			}
		}
	}, [&](const MTPDmessageActionTodoCompletions &data) {
		if (const auto done = item->Get<HistoryServiceTodoCompletions>()) {
			const auto list = done->msg
				? done->msg
				: owner().message(peer, done->msgId);
			if (const auto media = list ? list->media() : nullptr) {
				if (const auto todolist = media->todolist()) {
					todolist->apply(item, data);
				}
			}
		}
	}, [&](const MTPDmessageActionTodoAppendTasks &data) {
		if (const auto append = item->Get<HistoryServiceTodoAppendTasks>()) {
			const auto list = append->msg
				? append->msg
				: owner().message(peer, append->msgId);
			if (const auto media = list ? list->media() : nullptr) {
				if (const auto todolist = media->todolist()) {
					todolist->apply(data);
				}
			}
		}
	}, [&](const MTPDmessageActionPollAppendAnswer &data) {
		if (const auto append = item->Get<HistoryServicePollAppendAnswer>()) {
			const auto list = append->msg
				? append->msg
				: owner().message(peer, append->msgId);
			if (const auto media = list ? list->media() : nullptr) {
				if (const auto poll = media->poll()) {
					data.vanswer().match([&](const MTPDpollAnswer &answer) {
						auto parsed = PollAnswer();
						parsed.option = answer.voption().v;
						parsed.text = Api::ParseTextWithEntities(
							&session(),
							answer.vtext());
						if (!poll->answerByOption(parsed.option)) {
							poll->answers.push_back(std::move(parsed));
							++poll->version;
							owner().notifyPollUpdateDelayed(poll);
						}
					}, [](const auto &) {});
				}
			}
		}
	}, [&](const MTPDmessageActionPollDeleteAnswer &data) {
		if (const auto del = item->Get<HistoryServicePollDeleteAnswer>()) {
			const auto list = del->msg
				? del->msg
				: owner().message(peer, del->msgId);
			if (const auto media = list ? list->media() : nullptr) {
				if (const auto poll = media->poll()) {
					const auto option = del->answer.option;
					auto &answers = poll->answers;
					const auto size = answers.size();
					answers.erase(
						ranges::remove(answers, option, &PollAnswer::option),
						end(answers));
					if (answers.size() != size) {
						++poll->version;
						owner().notifyPollUpdateDelayed(poll);
					}
				}
			}
		}
	}, [&](const MTPDmessageActionStarGift &data) {
		if (data.is_auction_acquired() && data.vto_id()) {
			const auto to = peer->owner().peer(peerFromMTP(*data.vto_id()));
			data.vgift().match([&](const MTPDstarGift &data) {
				peer->owner().notifyGiftAuctionGot({ data.vid().v, to });
			}, [](const auto &) {});
		}
	}, [&](const MTPDmessageActionNoForwardsToggle &data) {
		if (const auto user = peer->asUser()) {
			const auto enabled = mtpIsTrue(data.vnew_value());
			user->setNoForwardsFlags(
				enabled && item->out(),
				enabled && !item->out());
		}
	}, [&](const MTPDmessageActionPaidMessagesPrice &data) {
		if (const auto channel = peer->asBroadcast()) {
			for (const auto &controller : session().windows()) {
				if (controller->activeChatCurrent().peer() == peer.get()) {
					channel->updateFullForced();
					break;
				}
			}
		}
	}, [](const auto &) {
	});
}

void History::viewHeightAdjusted(not_null<Element*> view, int delta) {
	if (view->data()->mainView() == view) {
		mainViewHeightAdjusted(view, delta);
	}
	owner().notifyViewHeightAdjusted(view, delta);
}

void History::mainViewHeightAdjusted(not_null<Element*> view, int delta) {
	const auto viewInBlock = view->indexInBlock();
	if (viewInBlock < 0 || _width <= 0) {
		return;
	}
	const auto block = view->block();
	for (auto i = viewInBlock + 1, count = int(block->messages.size())
		; i != count
		; ++i) {
		const auto view = block->messages[i].get();
		view->setY(view->y() + delta);
	}
	block->resizeGetHeight(
		_width,
		HistoryBlock::ResizeRequest::ResizePending);
	const auto blockInHistory = block->indexInHistory();
	for (auto i = blockInHistory + 1, count = int(blocks.size())
		; i != count
		; ++i) {
		const auto block = blocks[i].get();
		block->setY(block->y() + delta);
	}
	_height += delta;
}

void History::mainViewRemoved(
		not_null<HistoryBlock*> block,
		not_null<HistoryView::Element*> view) {
	Expects(_joinedMessage != view->data());
	Expects(_newPeerNameChange != view->data());
	Expects(_newPeerPhotoChange != view->data());

	if (_firstUnreadView == view) {
		getNextFirstUnreadMessage();
	}
	if (_unreadBarView == view) {
		_unreadBarView = nullptr;
	}
	if (scrollTopItem == view) {
		getNextScrollTopItem(block, view->indexInBlock());
	}
}

void History::newItemAdded(not_null<HistoryItem*> item, NewAddType type) {
	if (type == NewAddType::StreamedDraftFinish) {
		applyStreamedDraftFinish(item);
	}
	item->indexAsNewItem();
	item->addToMessagesIndex();
	if (const auto from = item->from() ? item->from()->asUser() : nullptr) {
		if (from == item->author()) {
			_sendActionPainter.clear(from);
			owner().sendActionManager().repliesPaintersClear(this, from);
		}
		from->madeAction(item->date());
	}
	item->contributeToSlowmode();
	auto notification = Data::ItemNotification{
		.item = item,
		.type = Data::ItemNotificationType::Message,
	};
	if (item->showNotification()) {
		item->notificationThread()->pushNotification(notification);
	}
	owner().notifyNewItemAdded(item);
	const auto stillShow = item->showNotification(); // Could be read already.
	if (stillShow) {
		Core::App().notifications().schedule(notification);
	}
	if (item->out()) {
		if (item->isFromScheduled() && unreadCountRefreshNeeded(item->id)) {
			if (!_unreadCountSuppressed) {
				if (unreadCountKnown()) {
					setUnreadCount(unreadCount() + 1);
				} else if (!isForum()) {
					auto &histories = owner().histories();
					histories.requestDialogEntry(this);
				}
			}
		} else {
			destroyUnreadBar();
		}
		if (!item->unread(this)) {
			outboxRead(item);
		}
		if (item->changesWallPaper()) {
			peer->updateFullForced();
		}
	} else {
		if (item->unread(this)) {
			if (!_unreadCountSuppressed) {
				if (unreadCountKnown()) {
					setUnreadCount(unreadCount() + 1);
				} else if (!isForum()) {
					auto &histories = owner().histories();
					histories.requestDialogEntry(this);
				}
			}
		} else {
			inboxRead(item);
		}
	}
	if (type != NewAddType::StreamedDraftFinish) {
		// In StreamedDraftFinish setRealId() already incremented this.
		item->incrementReplyToTopCounter();
	}
	if (!folderKnown()) {
		owner().histories().requestDialogEntry(this);
	}
	if (const auto topic = item->topic()) {
		topic->applyItemAdded(item);
	}
	if (const auto sublist = item->savedSublist()) {
		sublist->applyItemAdded(item);
	}
	if (const auto media = item->media()) {
		if (const auto gift = media->gift()) {
			if (const auto unique = gift->unique.get()) {
				if (unique->ownerId == session().userPeerId()
					|| unique->hostId == session().userPeerId()) {
					owner().emojiStatuses().refreshCollectibles();
				}
			}
		}
		if (type == NewAddType::Outgoing
			&& !item->isLocal()
			&& media->diceGameOutcome().stakeNanoTon > 0) {
			session().credits().tonLoad(true);
		}
	}
}

void History::applyStreamedDraftFinish(not_null<HistoryItem*> item) {
	session().changes().messageUpdated(
		item,
		Data::MessageUpdate::Flag::NewAdded);
	if (const auto bot = GuestChatBotForCurrentUser(item)) {
		session().topGuestChatBots().increment(bot, item->date());
	}
	applyReplyKeyboard(item);
	if (lastMessage() == item) {
		_lastServerMessage = item;
	} else {
		setLastMessage(item);
	}
	const auto dateChanged = [&](Dialogs::Entry *entry) {
		if (!entry
			|| entry->chatListMessage() != item
			|| entry->chatListTimeId() == item->date()) {
			return false;
		}
		entry->setChatListTimeId(item->date());
		return true;
	};
	if (dateChanged(this)) {
		if (const auto folder = this->folder()) {
			folder->oneListMessageChanged(item, item);
		}
		if (isLinkedCommunityMember()) {
			_communityInfo->oneListMessageChanged();
		}
	}
	if (const auto topic = item->topic(); dateChanged(topic)) {
		topic->forum()->listMessageChanged(item, item);
	}
	if (const auto sublist = item->savedSublist(); dateChanged(sublist)) {
		sublist->parent()->listMessageChanged(item, item);
	}
}

void History::registerClientSideMessage(not_null<HistoryItem*> item) {
	Expects(item->isHistoryEntry());
	Expects(IsClientMsgId(item->id));

	_clientSideMessages.emplace(item);
	session().changes().historyUpdated(this, UpdateFlag::ClientSideMessages);
}

void History::unregisterClientSideMessage(not_null<HistoryItem*> item) {
	const auto removed = _clientSideMessages.remove(item);
	Assert(removed);

	session().changes().historyUpdated(this, UpdateFlag::ClientSideMessages);
}

const base::flat_set<not_null<HistoryItem*>> &History::clientSideMessages() {
	return _clientSideMessages;
}

HistoryItem *History::latestSendingMessage() const {
	auto sending = ranges::views::all(
		_clientSideMessages
	) | ranges::views::filter([](not_null<HistoryItem*> item) {
		return item->isSending();
	});
	const auto i = ranges::max_element(sending, ranges::less(), [](
			not_null<HistoryItem*> item) {
		return std::pair(item->date(), item->id.bare);
	});
	return (i == sending.end()) ? nullptr : i->get();
}

HistoryBlock *History::prepareBlockForAddingItem() {
	if (isBuildingFrontBlock()) {
		if (_buildingFrontBlock->block) {
			return _buildingFrontBlock->block;
		}

		blocks.push_front(std::make_unique<HistoryBlock>(this));
		for (auto i = 0, l = int(blocks.size()); i != l; ++i) {
			blocks[i]->setIndexInHistory(i);
		}
		_buildingFrontBlock->block = blocks.front().get();
		if (_buildingFrontBlock->expectedItemsCount > 0) {
			_buildingFrontBlock->block->messages.reserve(
				_buildingFrontBlock->expectedItemsCount + 1);
		}
		return _buildingFrontBlock->block;
	}

	const auto addNewBlock = blocks.empty()
		|| (blocks.back()->messages.size() >= kNewBlockEachMessage);
	if (addNewBlock) {
		blocks.push_back(std::make_unique<HistoryBlock>(this));
		blocks.back()->setIndexInHistory(blocks.size() - 1);
		blocks.back()->messages.reserve(kNewBlockEachMessage);
	}
	return blocks.back().get();
}

void History::viewReplaced(not_null<const Element*> was, Element *now) {
	if (scrollTopItem == was) scrollTopItem = now;
	if (_firstUnreadView == was) _firstUnreadView = now;
	if (_unreadBarView == was) _unreadBarView = now;
}

void History::addItemToBlock(not_null<HistoryItem*> item) {
	Expects(!item->mainView());

	auto block = prepareBlockForAddingItem();

	block->messages.push_back(item->createView(_delegateMixin->delegate()));
	const auto view = block->messages.back().get();
	view->attachToBlock(block, block->messages.size() - 1);

	if (item->Has<HistoryServiceNoForwardsToggle>()) {
		if (const auto prev = view->previousInBlocks()) {
			if (const auto nfr = prev->data()->Get<HistoryServiceNoForwardsRequest>()) {
				if (!nfr->actionTaken) {
					nfr->actionTaken = true;
					if (nfr->expired) {
						owner().requestItemViewRefresh(prev->data());
					}
				}
			}
		}
	}

	if (isBuildingFrontBlock() && _buildingFrontBlock->expectedItemsCount > 0) {
		--_buildingFrontBlock->expectedItemsCount;
	}
}

void History::addEdgesToSharedMedia() {
	auto from = loadedAtTop() ? 0 : minMsgId();
	auto till = loadedAtBottom() ? ServerMaxMsgId : maxMsgId();
	for (auto i = 0; i != Storage::kSharedMediaTypeCount; ++i) {
		const auto type = static_cast<Storage::SharedMediaType>(i);
		session().storage().add(Storage::SharedMediaAddSlice(
			peer->id,
			MsgId(0), // topicRootId
			PeerId(0), // monoforumPeerId
			type,
			{},
			{ from, till }));
	}
}

void History::addOlderSlice(const QVector<MTPMessage> &slice) {
	if (slice.isEmpty()) {
		_loadedAtTop = true;
		checkLocalMessages();
		return;
	}
	if (const auto newest = maxMsgId()) {
		// WHY: a stale latest-page answer can arrive after older messages
		// were loaded; prepending it would break the order of blocks.
		const auto older = [&](const MTPMessage &message) {
			return IdFromMessage(message) <= newest;
		};
		if (ranges::none_of(slice, older)) {
			return;
		}
	}

	if (const auto added = createItems(slice); !added.empty()) {
		addCreatedOlderSlice(added);
	} else {
		// If no items were added it means we've loaded everything old.
		_loadedAtTop = true;
		addEdgesToSharedMedia();
	}
	checkLocalMessages();
	checkLastMessage();
}

void History::addCreatedOlderSlice(
		const std::vector<not_null<HistoryItem*>> &items) {
	startBuildingFrontBlock(items.size());
	for (const auto &item : items) {
		addItemToBlock(item);
	}
	finishBuildingFrontBlock();

	if (loadedAtBottom()) {
		// Add photos to overview and authors to lastAuthors.
		addItemsToLists(items);

		for (const auto &item : items) {
			if (const auto sublist = item->savedSublist()) {
				sublist->applyMaybeLast(item);
			}
		}
	}
	addToSharedMedia(items);
}

void History::addCreatedOlderLocalSlice(
		const std::vector<not_null<HistoryItem*>> &items) {
	if (items.empty()) {
		return;
	}
	for (const auto &item : items) {
		Expects(item->history() == this);
		Expects(item->isLocal());
		Expects(!item->mainView());
	}
	startBuildingFrontBlock(int(items.size()));
	for (const auto &item : items) {
		addItemToBlock(item);
	}
	finishBuildingFrontBlock();
}

void History::addCreatedLocalMessage(not_null<HistoryItem*> item) {
	Expects(item->history() == this);
	Expects(item->isLocal());
	Expects(!item->mainView());
	addItemToBlock(item);
	if (const auto last = lastMessage(); !last || item->id > last->id) {
		setLastMessage(item);
	}
}

void History::addCreatedLocalSliceBefore(
		MsgId beforeId,
		const std::vector<not_null<HistoryItem*>> &items) {
	if (items.empty()) {
		return;
	}
	for (const auto &item : items) {
		Expects(item->history() == this);
		Expects(item->isLocal());
		Expects(!item->mainView());
	}
	auto blockIndex = -1;
	auto itemIndex = -1;
	for (auto i = 0, l = int(blocks.size()); i != l; ++i) {
		const auto &messages = blocks[i]->messages;
		for (auto j = 0, m = int(messages.size()); j != m; ++j) {
			if (messages[j]->data()->id == beforeId) {
				blockIndex = i;
				itemIndex = j;
				break;
			}
		}
		if (blockIndex >= 0) {
			break;
		}
	}
	Expects(blockIndex >= 0);

	for (auto i = 0, l = int(items.size()); i != l; ++i) {
		addNewInTheMiddle(items[i], blockIndex, itemIndex + i);
	}
}

void History::addNewerSlice(const QVector<MTPMessage> &slice) {
	bool wasLoadedAtBottom = loadedAtBottom();

	if (slice.isEmpty()) {
		_loadedAtBottom = true;
		if (!lastMessage()) {
			setLastMessage(lastAvailableMessage());
		}
	}

	if (const auto added = createItems(slice); !added.empty()) {
		Assert(!isBuildingFrontBlock());

		for (const auto &item : added) {
			addItemToBlock(item);
		}

		addToSharedMedia(added);
	} else {
		_loadedAtBottom = true;
		setLastMessage(lastAvailableMessage());
		addEdgesToSharedMedia();
	}

	if (!wasLoadedAtBottom) {
		checkAddAllToUnreadMentions();
	}

	checkLocalMessages();
	checkLastMessage();
}

void History::checkLastMessage() {
	if (const auto last = lastMessage()) {
		if (!_loadedAtBottom && last->mainView()) {
			_loadedAtBottom = true;
			checkAddAllToUnreadMentions();
		}
	} else if (_loadedAtBottom) {
		setLastMessage(lastAvailableMessage());
	}
}

void History::addItemsToLists(
		const std::vector<not_null<HistoryItem*>> &items) {
	auto lastAuthors = (std::deque<not_null<UserData*>>*)nullptr;
	auto markupSenders = (base::flat_set<not_null<PeerData*>>*)nullptr;
	if (peer->isChat()) {
		lastAuthors = &peer->asChat()->lastAuthors;
		markupSenders = &peer->asChat()->markupSenders;
	} else if (peer->isMegagroup()) {
		// We don't add users to mgInfo->lastParticipants here.
		// We're scrolling back and we see messages from users that
		// could be gone from the megagroup already. It is fine for
		// chat->lastAuthors, because they're used only for field
		// autocomplete, but this is bad for megagroups, because its
		// lastParticipants are displayed in Profile as members list.
		markupSenders = &peer->asChannel()->mgInfo->markupSenders;
	}
	for (const auto &item : ranges::views::reverse(items)) {
		item->addToUnreadThings(HistoryUnreadThings::AddType::Existing);
		if (item->from()->id) {
			if (lastAuthors) { // chats
				if (auto user = item->from()->asUser()) {
					if (!base::contains(*lastAuthors, user)) {
						lastAuthors->push_back(user);
					}
				}
			}
		}
		applyLoadedReplyKeyboard(item, markupSenders);
	}

}

void History::applyLoadedReplyKeyboard(
		not_null<HistoryItem*> item,
		base::flat_set<not_null<PeerData*>> *markupSenders) {
	if (!item->author()->id) {
		return;
	}
	if (markupSenders) { // chats with bots
		if (!lastKeyboardInited && item->definesReplyKeyboard() && !item->out()) {
			const auto markupFlags = item->replyKeyboardFlags();
			if (!(markupFlags & ReplyMarkupFlag::Selective) || item->mentionsMe()) {
				bool wasKeyboardHide = markupSenders->contains(item->author());
				if (!wasKeyboardHide) {
					markupSenders->insert(item->author());
				}
				if (!(markupFlags & ReplyMarkupFlag::None)) {
					if (!lastKeyboardInited) {
						bool botNotInChat = false;
						if (peer->isChat()) {
							botNotInChat = (!Data::CanSendAnything(peer)
								|| !peer->asChat()->participants.empty())
								&& item->author()->isUser()
								&& !peer->asChat()->participants.contains(item->author()->asUser());
						} else if (peer->isMegagroup()) {
							botNotInChat = (!Data::CanSendAnything(peer)
								|| peer->asChannel()->mgInfo->botStatus != Data::BotStatus::Unknown)
								&& item->author()->isUser()
								&& !peer->asChannel()->mgInfo->bots.contains(item->author()->asUser());
						}
						if (wasKeyboardHide || botNotInChat) {
							clearLastKeyboard();
						} else {
							lastKeyboardInited = true;
							lastKeyboardId = item->id;
							lastKeyboardFrom = item->author()->id;
							lastKeyboardUsed = false;
						}
					}
				}
			}
		}
	} else if (!lastKeyboardInited && item->definesReplyKeyboard() && !item->out()) { // conversations with bots
		const auto markupFlags = item->replyKeyboardFlags();
		if (!(markupFlags & ReplyMarkupFlag::Selective) || item->mentionsMe()) {
			if (markupFlags & ReplyMarkupFlag::None) {
				clearLastKeyboard();
			} else {
				lastKeyboardInited = true;
				lastKeyboardId = item->id;
				lastKeyboardFrom = item->author()->id;
				lastKeyboardUsed = false;
			}
		}
	}
}

void History::checkAddAllToUnreadMentions() {
	if (!loadedAtBottom()) {
		return;
	}

	for (const auto &block : blocks) {
		for (const auto &message : block->messages) {
			const auto item = message->data();
			item->addToUnreadThings(HistoryUnreadThings::AddType::Existing);
		}
	}
}

void History::addToSharedMedia(
		const std::vector<not_null<HistoryItem*>> &items) {
	addToSharedMedia(items, {
		loadedAtTop() ? 0 : minMsgId(),
		loadedAtBottom() ? ServerMaxMsgId : maxMsgId(),
	});
}

void History::addReceivedToSharedMedia(const std::vector<MsgId> &ids) {
	auto items = std::vector<not_null<HistoryItem*>>();
	items.reserve(ids.size());
	for (const auto &id : ids) {
		if (const auto item = owner().message(peer, id)) {
			items.push_back(item);
		}
	}
	if (!items.empty()) {
		const auto [min, max] = ranges::minmax(ids);
		addToSharedMedia(items, { min, max });
	}
}

void History::addToSharedMedia(
		const std::vector<not_null<HistoryItem*>> &items,
		MsgRange noSkipRange) {
	std::vector<MsgId> medias[Storage::kSharedMediaTypeCount];
	auto topicsWithPinned = base::flat_set<not_null<Data::ForumTopic*>>();
	for (const auto &item : items) {
		if (const auto types = item->sharedMediaTypes()) {
			for (auto i = 0; i != Storage::kSharedMediaTypeCount; ++i) {
				const auto type = static_cast<Storage::SharedMediaType>(i);
				if (types.test(type)) {
					if (medias[i].empty()) {
						medias[i].reserve(items.size());
					}
					medias[i].push_back(item->id);
					if (type == Storage::SharedMediaType::Pinned) {
						if (const auto topic = item->topic()) {
							if (!topic->hasPinnedMessages()) {
								topicsWithPinned.emplace(topic);
							}
						}
					}
				}
			}
		}
	}
	for (auto i = 0; i != Storage::kSharedMediaTypeCount; ++i) {
		if (!medias[i].empty()) {
			const auto type = static_cast<Storage::SharedMediaType>(i);
			session().storage().add(Storage::SharedMediaAddSlice(
				peer->id,
				MsgId(0), // topicRootId
				PeerId(0), // monoforumPeerId
				type,
				std::move(medias[i]),
				noSkipRange));
			if (type == Storage::SharedMediaType::Pinned) {
				setHasPinnedMessages(true);
			}
		}
	}
	for (const auto &topic : topicsWithPinned) {
		topic->setHasPinnedMessages(true);
	}
}

void History::calculateFirstUnreadMessage() {
	if (!_inboxReadBefore) {
		return;
	}

	_firstUnreadView = nullptr;
	if (!unreadCount() || !trackUnreadMessages()) {
		return;
	}
	for (const auto &block : ranges::views::reverse(blocks)) {
		for (const auto &message : ranges::views::reverse(block->messages)) {
			const auto item = message->data();
			if (!item->isRegular()) {
				continue;
			} else if (!item->out()) {
				if (item->id >= *_inboxReadBefore) {
					_firstUnreadView = message.get();
				} else {
					return;
				}
			}
		}
	}
}

bool History::readInboxTillNeedsRequest(MsgId tillId) {
	Expects(!tillId || IsServerMsgId(tillId));

	readClientSideMessages();
	if (unreadMark()) {
		owner().histories().changeDialogUnreadMark(this, false);
	}
	DEBUG_LOG(("Reading: readInboxTillNeedsRequest is_server %1, before %2."
		).arg(Logs::b(IsServerMsgId(tillId))
		).arg(_inboxReadBefore.value_or(-666).bare));
	return IsServerMsgId(tillId) && (_inboxReadBefore.value_or(1) <= tillId);
}

void History::readClientSideMessages() {
	auto &histories = owner().histories();
	for (const auto &item : _clientSideMessages) {
		histories.readClientSideMessage(item);
	}
}

bool History::unreadCountRefreshNeeded(MsgId readTillId) const {
	return !unreadCountKnown()
		|| ((readTillId + 1) > _inboxReadBefore.value_or(0));
}

std::optional<int> History::countStillUnreadLocal(MsgId readTillId) const {
	if (!folderKnown()) {
		return std::nullopt;
	}
	if (isEmpty()) {
		// The message index is only built for the main chat view when the
		// new chat view is enabled; without it, fall back to a server sync.
		return base::options::value<bool>(kOptionUseNewChatView)
			? countStillUnreadLocalFromMessages(readTillId)
			: std::nullopt;
	}
	if (_inboxReadBefore) {
		const auto before = *_inboxReadBefore;
		DEBUG_LOG(("Reading: check before %1 with min %2 and max %3."
			).arg(before.bare
			).arg(minMsgId().bare
			).arg(maxMsgId().bare));
		if (minMsgId() <= before && maxMsgId() >= readTillId) {
			auto result = 0;
			for (const auto &block : blocks) {
				for (const auto &message : block->messages) {
					const auto item = message->data();
					if (!item->isRegular()
						|| (item->out() && !item->isFromScheduled())) {
						continue;
					} else if (item->id > readTillId) {
						break;
					} else if (item->id >= before) {
						++result;
					}
				}
			}
			DEBUG_LOG(("Reading: check before result %1 with existing %2"
				).arg(result
				).arg(_unreadCount.value_or(-666)));
			if (_unreadCount) {
				return std::max(*_unreadCount - result, 0);
			}
		}
	}
	const auto minimalServerId = minMsgId();
	DEBUG_LOG(("Reading: check at end loaded from %1 loaded %2 - %3").arg(
		QString::number(minimalServerId.bare),
		Logs::b(loadedAtBottom()),
		Logs::b(loadedAtTop())));
	if (!loadedAtBottom()
		|| (!loadedAtTop() && !minimalServerId)
		|| minimalServerId > readTillId) {
		return std::nullopt;
	}
	auto result = 0;
	for (const auto &block : ranges::views::reverse(blocks)) {
		for (const auto &message : ranges::views::reverse(block->messages)) {
			const auto item = message->data();
			if (item->isRegular()) {
				if (item->id <= readTillId) {
					return result;
				} else if (!item->out()) {
					++result;
				}
			}
		}
	}
	DEBUG_LOG(("Reading: check at end counted %1").arg(result));
	return result;
}

std::optional<int> History::countStillUnreadLocalFromMessages(
		MsgId readTillId) const {
	const auto messages = const_cast<History*>(this)->maybeMessages();
	if (!messages) {
		return std::nullopt;
	}
	return messages->countAfter(readTillId, kCountUnreadMessagesLimit, [&](
			MsgId id) {
		const auto item = owner().message(peer->id, id);
		return item
			&& item->isRegular()
			&& !item->out();
	});
}

void History::applyInboxReadUpdate(
		FolderId folderId,
		MsgId upTo,
		int stillUnread,
		int32 channelPts) {
	const auto folder = folderId ? owner().folderLoaded(folderId) : nullptr;
	if (folder && this->folder() != folder) {
		// If history folder is unknown or not synced, request both.
		owner().histories().requestDialogEntry(this);
		owner().histories().requestDialogEntry(folder);
	}
	if (_inboxReadBefore.value_or(1) <= upTo) {
		if (!peer->isChannel() || peer->asChannel()->pts() == channelPts) {
			inboxRead(upTo, stillUnread);
		} else {
			inboxRead(upTo);
		}
	}
}

void History::inboxRead(MsgId upTo, std::optional<int> stillUnread) {
	if (stillUnread.has_value() && folderKnown()) {
		setUnreadCount(*stillUnread);
	} else if (const auto still = countStillUnreadLocal(upTo)) {
		setUnreadCount(*still);
	} else {
		owner().histories().requestDialogEntry(this);
	}
	setInboxReadTill(upTo);
	if (_pendingReadTill && upTo >= _pendingReadTill) {
		setPendingReadTill(0);
	}
	updateChatListEntry();
	if (const auto to = peer->migrateTo()) {
		if (const auto migrated = peer->owner().historyLoaded(to->id)) {
			migrated->updateChatListEntry();
		}
	}

	_firstUnreadView = nullptr;
	Core::App().notifications().clearIncomingFromHistory(this, upTo);
}

void History::inboxRead(not_null<const HistoryItem*> wasRead) {
	if (wasRead->isRegular()) {
		inboxRead(wasRead->id);
	}
}

void History::outboxRead(MsgId upTo) {
	setOutboxReadTill(upTo);
	if (const auto last = chatListMessage()) {
		if (last->out() && last->isRegular() && last->id <= upTo) {
			session().changes().messageUpdated(
				last,
				Data::MessageUpdate::Flag::DialogRowRepaint);
		}
	}
	updateChatListEntry();
	session().changes().historyUpdated(this, UpdateFlag::OutboxRead);
}

void History::outboxRead(not_null<const HistoryItem*> wasRead) {
	if (wasRead->isRegular()) {
		outboxRead(wasRead->id);
	}
}

MsgId History::loadAroundId() const {
	if (_unreadCount && *_unreadCount > 0 && _inboxReadBefore) {
		return *_inboxReadBefore;
	}
	return MsgId(0);
}

bool History::inboxReadTillKnown() const {
	return _inboxReadBefore.has_value();
}

MsgId History::inboxReadTillId() const {
	return _inboxReadBefore.value_or(1) - 1;
}

MsgId History::outboxReadTillId() const {
	return _outboxReadBefore.value_or(1) - 1;
}

HistoryItem *History::lastAvailableMessage() const {
	return isEmpty() ? nullptr : blocks.back()->messages.back()->data().get();
}

int History::unreadCount() const {
	return _unreadCount ? *_unreadCount : 0;
}

bool History::unreadCountKnown() const {
	return _unreadCount.has_value();
}

bool History::useMyUnreadInParent() const {
	return !isForum() && !amMonoforumAdmin();
}

MsgId History::pendingReadTill() const {
	return _pendingReadTill;
}

void History::setPendingReadTill(MsgId till) {
	{
		const auto notifier = unreadStateChangeNotifier(
			useMyUnreadInParent());
		_pendingReadTill = till;
		_pendingReadCount = till ? unreadCount() : 0;
		if (isLinkedCommunityMember()) {
			_communityInfo->oneUnreadStateChanged();
		}
	}
	updateChatListEntry();
}

void History::setUnreadCountSuppressed(bool suppressed) {
	_unreadCountSuppressed = suppressed;
}

void History::setUnreadCount(int newUnreadCount, MsgId removedId) {
	Expects(folderKnown());

	if (_unreadCount == newUnreadCount) {
		return;
	}
	const auto notifier = unreadStateChangeNotifier(useMyUnreadInParent());
	if (_pendingReadTill && newUnreadCount < unreadCount()) {
		if (removedId > _pendingReadTill) {
			accumulate_min(_pendingReadCount, newUnreadCount);
		} else {
			const auto decrease = unreadCount() - newUnreadCount;
			_pendingReadCount = std::max(_pendingReadCount - decrease, 0);
		}
		if (!_pendingReadCount) {
			_pendingReadTill = 0;
		}
	}
	_unreadCount = newUnreadCount;

	const auto lastOutgoing = [&] {
		const auto last = lastMessage();
		return last
			&& last->isRegular()
			&& loadedAtBottom()
			&& !isEmpty()
			&& blocks.back()->messages.back()->data() == last
			&& last->out();
	}();
	if (newUnreadCount == 1 && !lastOutgoing) {
		if (loadedAtBottom()) {
			_firstUnreadView = !isEmpty()
				? blocks.back()->messages.back().get()
				: nullptr;
		}
		if (const auto last = msgIdForRead()) {
			setInboxReadTill(last - 1);
		}
	} else if (!newUnreadCount) {
		_firstUnreadView = nullptr;
		if (const auto last = msgIdForRead()) {
			setInboxReadTill(last);
		}
	} else if (!_firstUnreadView && !_unreadBarView && loadedAtBottom()) {
		calculateFirstUnreadMessage();
	}
	if (isLinkedCommunityMember()) {
		_communityInfo->oneUnreadStateChanged();
	}
}

void History::setUnreadMark(bool unread) {
	if (clearUnreadOnClientSide()) {
		unread = false;
	}
	if (unreadMark() == unread) {
		return;
	}
	const auto notifier = unreadStateChangeNotifier(
		useMyUnreadInParent() && !unreadCount());
	Thread::setUnreadMarkFlag(unread);
	if (isLinkedCommunityMember()) {
		_communityInfo->oneUnreadStateChanged();
	}
}

void History::setFakeUnreadWhileOpened(bool enabled) {
	if (fakeUnreadWhileOpened() == enabled) {
		return;
	} else if (enabled) {
		if (!inChatList()) {
			return;
		}
		const auto state = chatListBadgesState();
		if (!state.unread && !state.mention) {
			return;
		}
	}
	if (enabled) {
		_flags |= Flag::FakeUnreadWhileOpened;
	} else {
		_flags &= ~Flag::FakeUnreadWhileOpened;
	}
	owner().chatsFilters().refreshHistory(this);
}

bool History::fakeUnreadWhileOpened() const {
	return (_flags & Flag::FakeUnreadWhileOpened);
}

void History::setMuted(bool muted) {
	if (this->muted() == muted) {
		return;
	} else {
		const auto state = useMyUnreadInParent()
			? computeBadgesState()
			: Dialogs::BadgesState();
		const auto notify = (state.unread || state.reaction || state.poll);
		const auto notifier = unreadStateChangeNotifier(notify);
		Thread::setMuted(muted);
	}
	session().changes().peerUpdated(
		peer,
		Data::PeerUpdate::Flag::Notifications);
	owner().chatsFilters().refreshHistory(this);
	if (const auto forum = peer->forum()) {
		owner().notifySettings().forumParentMuteUpdated(forum);
	}
	if (const auto channel = peer->asChannel()) {
		if (channel->isCommunity()) {
			owner().notifySettings().communityParentMuteUpdated(channel);
		}
	}
}

void History::getNextFirstUnreadMessage() {
	Expects(_firstUnreadView != nullptr);

	const auto block = _firstUnreadView->block();
	const auto index = _firstUnreadView->indexInBlock();
	const auto setFromMessage = [&](const auto &view) {
		if (view->data()->isRegular()) {
			_firstUnreadView = view.get();
			return true;
		}
		return false;
	};
	if (index >= 0) {
		const auto count = int(block->messages.size());
		for (auto i = index + 1; i != count; ++i) {
			const auto &message = block->messages[i];
			if (setFromMessage(message)) {
				return;
			}
		}
	}

	const auto count = int(blocks.size());
	for (auto j = block->indexInHistory() + 1; j != count; ++j) {
		for (const auto &message : blocks[j]->messages) {
			if (setFromMessage(message)) {
				return;
			}
		}
	}
	_firstUnreadView = nullptr;
}

MsgId History::nextNonHistoryEntryId() {
	return owner().nextNonHistoryEntryId();
}

bool History::folderKnown() const {
	return _folder.has_value();
}

Data::Folder *History::folder() const {
	return _folder.value_or(nullptr);
}

void History::setFolder(
		not_null<Data::Folder*> folder,
		HistoryItem *folderDialogItem) {
	setFolderPointer(folder);
	if (folderDialogItem) {
		setLastServerMessage(folderDialogItem);
	}
}

void History::clearFolder() {
	setFolderPointer(nullptr);
}

void History::setupLocalOnlyEntry() {
	clearFolder();
	setLastServerMessage(nullptr);
	if (!unreadCountKnown()) {
		setUnreadCount(0);
	}
	_loadedAtBottom = true;
}

void History::setFolderPointer(Data::Folder *folder) {
	if (_folder == folder) {
		return;
	}
	if (isPinnedDialog(FilterId())) {
		owner().setChatPinned(this, FilterId(), false);
	}
	const auto wasKnown = folderKnown();
	const auto wasInList = inChatList();
	if (wasInList) {
		removeFromChatList(0, owner().chatsListFor(this));
	}
	const auto was = _folder.value_or(nullptr);
	_folder = folder;
	if (was) {
		was->unregisterOne(this);
	}
	if (wasInList) {
		addToChatList(0, owner().chatsListFor(this));

		owner().chatsFilters().refreshHistory(this);
		updateChatListEntry();

		owner().chatsListChanged(was);
		owner().chatsListChanged(folder);
	} else if (!wasKnown) {
		updateChatListSortPosition();
	}
	if (folder) {
		folder->registerOne(this);
	}
	session().changes().historyUpdated(this, UpdateFlag::Folder);
}

void History::updateCommunityRegistration() {
	const auto communityId = Data::PeerLinkedCommunityId(peer);
	const auto info = communityId
		? owner().channel(communityId)->ensuredCommunityInfo().get()
		: nullptr;
	if (_communityInfo == info) {
		return;
	}
	const auto listFor = [&](Data::CommunityInfo *info)
	-> Dialogs::MainList* {
		if (info
			&& info->collapsedInChatLists()
			&& info->channel() != peer) {
			return info->chatsList();
		}
		return owner().chatsList(folder());
	};
	const auto wasInList = inChatList();
	const auto wasList = wasInList ? listFor(_communityInfo) : nullptr;
	const auto nowList = wasInList ? listFor(info) : nullptr;
	const auto moving = wasInList && (wasList != nowList);
	if (moving) {
		removeFromChatList(0, wasList);
	}
	if (const auto was = base::take(_communityInfo)) {
		was->unregisterOne(this);
	}
	_communityInfo = info;
	if (info) {
		info->registerOne(this);
	}
	if (moving) {
		addToChatList(0, nowList);
		updateChatListEntry();
	}
}

void History::communityChatsListDateChanged(TimeId wasDate) {
	if (isLinkedCommunityMember()) {
		_communityInfo->oneChatsListDateChanged(wasDate, chatListTimeId());
	}
}

bool History::isLinkedCommunityMember() const {
	return _communityInfo && Data::CommunityChatJoined(this);
}

int History::chatListNameVersion() const {
	return peer->nameVersion();
}

void History::hasUnreadMentionChanged(bool has) {
	if (isForum()) {
		return;
	}
	auto was = chatListUnreadState();
	if (has) {
		was.mentions = 0;
	} else {
		was.mentions = 1;
	}
	notifyUnreadStateChange(was);
}

void History::hasUnreadReactionChanged(bool has) {
	if (isForum()) {
		return;
	}
	auto was = chatListUnreadState();
	if (has) {
		was.reactions = was.reactionsMuted = 0;
	} else {
		was.reactions = 1;
		was.reactionsMuted = muted() ? was.reactions : 0;
	}
	notifyUnreadStateChange(was);
}

void History::hasUnreadPollVoteChanged(bool has) {
	if (isForum()) {
		return;
	}
	auto was = chatListUnreadState();
	if (has) {
		was.polls = was.pollsMuted = 0;
	} else {
		was.polls = 1;
		was.pollsMuted = muted() ? was.polls : 0;
	}
	notifyUnreadStateChange(was);
}

void History::applyPinnedUpdate(const MTPDupdateDialogPinned &data) {
	const auto folderId = data.vfolder_id().value_or_empty();
	if (!folderKnown()) {
		if (folderId) {
			setFolder(owner().folder(folderId));
		} else {
			clearFolder();
		}
	}
	owner().setChatPinned(this, FilterId(), data.is_pinned());
}

TimeId History::adjustedChatListTimeId() const {
	const auto hint = _topMessageHint ? _topMessageHint->date() : TimeId();
	const auto result = std::max({
		chatListTimeId(),
		hint,
		(peer->displayAsForum() || peer->amMonoforumAdmin())
			? TimeId()
			: voiceDraftDate(),
	});
	if (const auto channel = peer->asChannel()) {
		if (channel->isCommunity()) {
			if (const auto info = channel->communityInfo()) {
				return std::max(result, info->chatsListDate());
			}
		}
	}
	if (const auto draft = cloudDraft(MsgId(), PeerId())) {
		if (!peer->forum()
			&& !Data::DraftIsNull(draft)
			&& !session().supportMode()) {
			return std::max(result, draft->date);
		}
	}
	return result;
}

void History::countScrollState(int top) {
	std::tie(scrollTopItem, scrollTopOffset) = findItemAndOffset(top);
}

auto History::findItemAndOffset(int top) const -> std::pair<Element*, int> {
	if (const auto element = findScrollTopItem(top)) {
		return { element, (top - element->block()->y() - element->y()) };
	}
	return {};
}

auto History::findScrollTopItem(int top) const -> Element* {
	if (isEmpty()) {
		return nullptr;
	}

	auto itemIndex = 0;
	auto blockIndex = 0;
	auto itemTop = 0;
	if (scrollTopItem) {
		itemIndex = scrollTopItem->indexInBlock();
		blockIndex = scrollTopItem->block()->indexInHistory();
		itemTop = blocks[blockIndex]->y() + scrollTopItem->y();
	}
	if (itemTop > top) {
		// go backward through history while we don't find an item that starts above
		do {
			const auto &block = blocks[blockIndex];
			for (--itemIndex; itemIndex >= 0; --itemIndex) {
				const auto view = block->messages[itemIndex].get();
				itemTop = block->y() + view->y();
				if (itemTop <= top) {
					return view;
				}
			}
			if (--blockIndex >= 0) {
				itemIndex = blocks[blockIndex]->messages.size();
			} else {
				break;
			}
		} while (true);

		return blocks.front()->messages.front().get();
	}
	// go forward through history while we don't find the last item that starts above
	for (auto blocksCount = int(blocks.size()); blockIndex < blocksCount; ++blockIndex) {
		const auto &block = blocks[blockIndex];
		for (auto itemsCount = int(block->messages.size()); itemIndex < itemsCount; ++itemIndex) {
			itemTop = block->y() + block->messages[itemIndex]->y();
			if (itemTop > top) {
				Assert(itemIndex > 0 || blockIndex > 0);
				if (itemIndex > 0) {
					return block->messages[itemIndex - 1].get();
				}
				return blocks[blockIndex - 1]->messages.back().get();
			}
		}
		itemIndex = 0;
	}
	return blocks.back()->messages.back().get();
}

void History::getNextScrollTopItem(HistoryBlock *block, int32 i) {
	++i;
	if (i > 0 && i < block->messages.size()) {
		scrollTopItem = block->messages[i].get();
		return;
	}
	int j = block->indexInHistory() + 1;
	if (j > 0 && j < blocks.size()) {
		scrollTopItem = blocks[j]->messages.front().get();
		return;
	}
	scrollTopItem = nullptr;
}

void History::addUnreadBar() {
	if (!_unreadBarView && _firstUnreadView && unreadCount()) {
		_unreadBarView = _firstUnreadView;
		_unreadBarView->createUnreadBar(tr::lng_unread_bar_some());
	}
}

void History::destroyUnreadBar() {
	if (const auto view = base::take(_unreadBarView)) {
		view->destroyUnreadBar();
	}
}

HistoryView::Element *History::unreadBar() const {
	return _unreadBarView;
}

HistoryView::Element *History::firstUnreadMessage() const {
	return _firstUnreadView;
}

not_null<HistoryItem*> History::addNewInTheMiddle(
		not_null<HistoryItem*> item,
		int blockIndex,
		int itemIndex) {
	Expects(blockIndex >= 0);
	Expects(blockIndex < blocks.size());
	Expects(itemIndex >= 0);
	Expects(itemIndex <= blocks[blockIndex]->messages.size());

	const auto &block = blocks[blockIndex];

	const auto it = block->messages.insert(
		block->messages.begin() + itemIndex,
		item->createView(_delegateMixin->delegate()));
	(*it)->attachToBlock(block.get(), itemIndex);
	if (itemIndex + 1 < block->messages.size()) {
		for (auto i = itemIndex + 1, l = int(block->messages.size()); i != l; ++i) {
			block->messages[i]->setIndexInBlock(i);
		}
		block->messages[itemIndex + 1]->previousInBlocksChanged();
	} else if (blockIndex + 1 < blocks.size() && !blocks[blockIndex + 1]->messages.empty()) {
		blocks[blockIndex + 1]->messages.front()->previousInBlocksChanged();
	} else {
		(*it)->nextInBlocksRemoved();
	}

	return item;
}

History *History::migrateSibling() const {
	const auto addFromId = [&] {
		if (const auto from = peer->migrateFrom()) {
			return from->id;
		} else if (const auto to = peer->migrateTo()) {
			return to->id;
		}
		return PeerId(0);
	}();
	return owner().historyLoaded(addFromId);
}

Dialogs::UnreadState History::chatListUnreadState() const {
	if (const auto forum = peer->forum()) {
		return AdjustedForumUnreadState(
			forum->topicsList()->visibleUnreadState());
	} else if (const auto monoforum = peer->monoforum()) {
		return AdjustedForumUnreadState(
			withMyMuted(monoforum->chatsList()->visibleUnreadState()));
	}
	return computeUnreadState();
}

Dialogs::BadgesState History::chatListBadgesState() const {
	const auto channel = peer->asChannel();
	if (channel && channel->isCommunity()) {
		if (const auto info = channel->communityInfo()) {
			auto state = Dialogs::UnreadState();
			for (const auto &history : info->histories()) {
				if (!history->pendingRemoval() && !history->pendingClear()) {
					state += history->chatListUnreadState();
				}
			}
			return Dialogs::BadgesForUnread(
				state,
				Dialogs::CountInBadge::Chats,
				Dialogs::IncludeInBadge::All);
		}
		return computeBadgesState();
	} else if (const auto forum = peer->forum()) {
		return adjustBadgesStateByFolder(
			Dialogs::BadgesForUnread(
				forum->topicsList()->visibleUnreadState(),
				Dialogs::CountInBadge::Chats,
				Dialogs::IncludeInBadge::UnmutedOrAll));
	} else if (const auto monoforum = peer->monoforum()) {
		return adjustBadgesStateByFolder(
			Dialogs::BadgesForUnread(
				withMyMuted(monoforum->chatsList()->visibleUnreadState()),
				Dialogs::CountInBadge::Chats,
				Dialogs::IncludeInBadge::All));
	}
	return computeBadgesState();
}

Dialogs::BadgesState History::computeBadgesState() const {
	return adjustBadgesStateByFolder(
		Dialogs::BadgesForUnread(
			computeUnreadState(),
			Dialogs::CountInBadge::Messages,
			Dialogs::IncludeInBadge::All));
}

Dialogs::BadgesState History::adjustBadgesStateByFolder(
		Dialogs::BadgesState state) const {
	if (folder()) {
		state.mentionMuted
			= state.reactionMuted
			= state.pollMuted
			= state.unreadMuted
			= true;
	}
	return state;
}

Dialogs::UnreadState History::computeUnreadState() const {
	auto result = Dialogs::UnreadState();
	const auto count = unreadCount() - _pendingReadCount;
	const auto mark = !count && !_pendingReadTill && unreadMark();
	const auto muted = this->muted();
	result.messages = count;
	result.chats = count ? 1 : 0;
	result.marks = mark ? 1 : 0;
	result.mentions = unreadMentions().has() ? 1 : 0;
	result.reactions = unreadReactions().has() ? 1 : 0;
	result.polls = unreadPollVotes().has() ? 1 : 0;
	result.messagesMuted = muted ? result.messages : 0;
	result.chatsMuted = muted ? result.chats : 0;
	result.marksMuted = muted ? result.marks : 0;
	result.reactionsMuted = muted ? result.reactions : 0;
	result.pollsMuted = muted ? result.polls : 0;
	result.known = _unreadCount.has_value();
	return result;
}

Dialogs::UnreadState History::withMyMuted(Dialogs::UnreadState state) const {
	if (muted()) {
		state.chatsMuted = state.chats;
		state.marksMuted = state.marks;
		state.messagesMuted = state.messages;
		state.reactionsMuted = state.reactions;
		state.pollsMuted = state.polls;
	}
	return state;
}

void History::allowChatListMessageResolve() {
	if (_flags & Flag::ResolveChatListMessage) {
		return;
	}
	_flags |= Flag::ResolveChatListMessage;
	if (!chatListMessageKnown()) {
		requestChatListMessage();
	} else {
		resolveChatListMessageGroup();
	}
}

void History::resolveChatListMessageGroup() {
	const auto item = _chatListMessage.value_or(nullptr);
	if (!(_flags & Flag::ResolveChatListMessage)
		|| !item
		|| !hasOrphanMediaGroupPart()) {
		return;
	}
	// If we set a single album part, request the full album.
	const auto withImages = !item->toPreview({
		.hideSender = true,
		.hideCaption = true }).images.empty();
	if (withImages) {
		owner().histories().requestGroupAround(item);
	}
	if (unreadCountKnown() && !unreadCount()) {
		// When we add just one last item, like we do while loading dialogs,
		// we want to remove a single added grouped media, otherwise it will
		// jump once we open the message history (first we show only that
		// media, then we load the rest of the group and show the group).
		//
		// That way when we open the message history we show nothing until a
		// whole history part is loaded, it certainly will contain the group.
		clear(ClearType::Unload);
	}
}

HistoryItem *History::chatListMessage() const {
	return _chatListMessage.value_or(nullptr);
}

bool History::chatListMessageKnown() const {
	return _chatListMessage.has_value();
}

const QString &History::chatListName() const {
	if (const auto broadcast = peer->monoforumBroadcast()) {
		return broadcast->name();
	}
	return peer->name();
}

const QString &History::chatListNameSortKey() const {
	return _chatListNameSortKey;
}

void History::refreshChatListNameSortKey() {
	_chatListNameSortKey = TextUtilities::NameSortKey(peer->name());
}

const base::flat_set<QString> &History::chatListNameWords() const {
	if (const auto user = peer->secretChatUser()) {
		return user->nameWords();
	}
	return peer->nameWords();
}

const base::flat_set<QChar> &History::chatListFirstLetters() const {
	if (const auto user = peer->secretChatUser()) {
		return user->nameFirstLetters();
	}
	return peer->nameFirstLetters();
}

void History::chatListPreloadData() {
	peer->loadUserpic();
	allowChatListMessageResolve();
}

void History::paintUserpic(
		QPainter &p,
		Ui::PeerUserpicView &view,
		const Dialogs::Ui::PaintContext &context) const {
	peer->paintUserpic(
		p,
		view,
		context.st->padding.left(),
		context.st->padding.top(),
		context.st->photoSize);
}

void History::startBuildingFrontBlock(int expectedItemsCount) {
	Assert(!isBuildingFrontBlock());
	Assert(expectedItemsCount > 0);

	_buildingFrontBlock = std::make_unique<BuildingBlock>();
	_buildingFrontBlock->expectedItemsCount = expectedItemsCount;
}

void History::finishBuildingFrontBlock() {
	Expects(isBuildingFrontBlock());

	// Some checks if there was some message history already
	if (const auto block = base::take(_buildingFrontBlock)->block) {
		if (blocks.size() > 1) {
			// ... item, item, item, last ], [ first, item, item ...
			const auto first = blocks[1]->messages.front().get();

			// we've added a new front block, so previous item for
			// the old first item of a first block was changed
			first->previousInBlocksChanged();

			if (first->data()->Has<HistoryServiceNoForwardsToggle>()) {
				const auto last = block->messages.back()->data();
				if (const auto nfr = last->Get<HistoryServiceNoForwardsRequest>()) {
					if (!nfr->actionTaken) {
						nfr->actionTaken = true;
						if (nfr->expired) {
							owner().requestItemViewRefresh(last);
						}
					}
				}
			}
		} else {
			block->messages.back()->nextInBlocksRemoved();
		}
	}
}

bool History::loadedAtBottom() const {
	return _loadedAtBottom;
}

bool History::loadedAtTop() const {
	return _loadedAtTop;
}

void History::markLoadedAtTop() {
	if (_loadedAtTop) {
		return;
	}
	_loadedAtTop = true;
	checkLocalMessages();
	addEdgesToSharedMedia();
}

bool History::hasGuestChatBotMessages() const {
	return _flags & Flag::HasGuestChatBotMessages;
}

void History::setHasGuestChatBotMessages() {
	_flags |= Flag::HasGuestChatBotMessages;
}

bool History::isReadyFor(MsgId msgId) {
	if (msgId < 0 && -msgId < ServerMaxMsgId && peer->migrateFrom()) {
		// Old group history.
		return owner().history(peer->migrateFrom()->id)->isReadyFor(-msgId);
	}

	if (msgId == ShowAtTheEndMsgId) {
		return loadedAtBottom();
	}
	if (msgId == ShowAtUnreadMsgId) {
		if (const auto migratePeer = peer->migrateFrom()) {
			if (const auto migrated = owner().historyLoaded(migratePeer)) {
				if (migrated->unreadCount()) {
					return migrated->isReadyFor(msgId);
				}
			}
		}
		if (unreadCount() && _inboxReadBefore) {
			if (!isEmpty()) {
				return (loadedAtTop() || minMsgId() <= *_inboxReadBefore)
					&& (loadedAtBottom() || maxMsgId() >= *_inboxReadBefore);
			}
			return false;
		}
		return loadedAtBottom();
	}
	const auto item = owner().message(peer, msgId);
	return item && (item->history() == this) && item->mainView();
}

void History::getReadyFor(MsgId msgId) {
	if (msgId < 0 && -msgId < ServerMaxMsgId && peer->migrateFrom()) {
		const auto migrated = owner().history(peer->migrateFrom()->id);
		migrated->getReadyFor(-msgId);
		if (migrated->isEmpty()) {
			clear(ClearType::Unload);
		}
		return;
	}
	if (msgId == ShowAtUnreadMsgId) {
		if (const auto migratePeer = peer->migrateFrom()) {
			if (const auto migrated = owner().historyLoaded(migratePeer)) {
				if (migrated->unreadCount()) {
					clear(ClearType::Unload);
					migrated->getReadyFor(msgId);
					return;
				}
			}
		}
	}
	if (!isReadyFor(msgId)) {
		clear(ClearType::Unload);
		if (const auto migratePeer = peer->migrateFrom()) {
			if (const auto migrated = owner().historyLoaded(migratePeer)) {
				migrated->clear(ClearType::Unload);
			}
		}
		if ((msgId == ShowAtTheEndMsgId)
			|| (msgId == ShowAtUnreadMsgId && !unreadCount())) {
			_loadedAtBottom = true;
		}
	}
}

void History::setNotLoadedAtBottom() {
	_loadedAtBottom = false;

	session().storage().invalidate(
		Storage::SharedMediaInvalidateBottom(peer->id));
	if (const auto messages = _messages.get()) {
		messages->invalidateBottom();
	}
}

void History::clearSharedMedia() {
	session().storage().remove(
		Storage::SharedMediaRemoveAll(peer->id));
}

void History::setLastServerMessage(HistoryItem *item) {
	_lastServerMessage = item;
	if (_lastMessage
		&& *_lastMessage
		&& !(*_lastMessage)->isRegular()
		&& (!item || (*_lastMessage)->date() > item->date())) {
		return;
	}
	setLastMessage(item);
}

void History::setLastMessage(HistoryItem *item) {
	if (_lastMessage && *_lastMessage == item) {
		if (const auto hint = _topMessageHint.get()) {
			hint->lastMessageSet(item, false);
		}
		return;
	}
	_lastMessage = item;
	if (!item || item->isRegular()) {
		_lastServerMessage = item;
	}
	if (peer->migrateTo()) {
		// We don't want to request last message for all deactivated chats.
		// This is a heavy request for them, because we need to get last
		// two items by messages.getHistory to skip the migration message.
		setChatListMessageUnknown();
	} else {
		setChatListMessageFromLast();
		if (!chatListMessageKnown()) {
			setFakeChatListMessage();
		}
	}
	if (const auto hint = _topMessageHint.get()) {
		hint->lastMessageSet(item, true);
	}
}

void History::refreshChatListMessage() {
	const auto known = chatListMessageKnown();
	setChatListMessageFromLast();
	if (known && !_chatListMessage) {
		requestChatListMessage();
	}
}

void History::setChatListMessage(HistoryItem *item) {
	if (_chatListMessage && *_chatListMessage == item) {
		return;
	}
	const auto wasKnown = _chatListMessage.has_value();
	const auto was = _chatListMessage.value_or(nullptr);
	if (item) {
		if (item->isSponsored()) {
			return;
		}
		if (_chatListMessage
			&& *_chatListMessage
			&& !(*_chatListMessage)->isRegular()
			&& (*_chatListMessage)->date() > item->date()) {
			return;
		}
		_chatListMessage = item;
		setChatListTimeId(item->date());
		resolveChatListMessageGroup();
	} else if (!_chatListMessage || *_chatListMessage) {
		_chatListMessage = nullptr;
		updateChatListEntry();
	}
	if (const auto folder = this->folder()) {
		folder->oneListMessageChanged(was, item);
	}
	if (_communityInfo
		&& peer->isUser()
		&& (!wasKnown || ((was != nullptr) != (item != nullptr)))) {
		_communityInfo->refreshOneMembership(this);
	} else if (isLinkedCommunityMember()) {
		_communityInfo->oneListMessageChanged();
	}
	if (const auto to = peer->migrateTo()) {
		if (const auto history = owner().historyLoaded(to)) {
			if (!history->chatListMessageKnown()) {
				history->requestChatListMessage();
			}
		}
	}
}

auto History::computeChatListMessageFromLast() const
-> std::optional<HistoryItem*> {
	if (!_lastMessage) {
		return _lastMessage;
	}

	// In migrated groups we want to skip essential message
	// about migration in the chats list and display the last
	// non-migration message from the original legacy group.
	const auto last = lastMessage();
	if (!last || !last->isGroupMigrate()) {
		return _lastMessage;
	}
	if (peer->isChat()) {
		// In chats we try to take the item before the 'last', which
		// is the empty-displayed migration message.
		if (!loadedAtBottom()) {
			// We don't know the tail of the history.
			return std::nullopt;
		}
		const auto before = [&]() -> HistoryItem* {
			for (const auto &block : ranges::views::reverse(blocks)) {
				const auto &messages = block->messages;
				for (const auto &item : ranges::views::reverse(messages)) {
					if (item->data() != last) {
						return item->data();
					}
				}
			}
			return nullptr;
		}();
		if (before) {
			// We found a message that is not the migration one.
			return before;
		} else if (loadedAtTop()) {
			// No other messages in this history.
			return _lastMessage;
		}
		return std::nullopt;
	} else if (const auto from = migrateFrom()) {
		// In megagroups we just try to use
		// the message from the original group.
		return from->chatListMessageKnown()
			? std::make_optional(from->chatListMessage())
			: std::nullopt;
	}
	return _lastMessage;
}

void History::setChatListMessageFromLast() {
	if (const auto good = computeChatListMessageFromLast()) {
		setChatListMessage(*good);
	} else {
		setChatListMessageUnknown();
	}
}

void History::setChatListMessageUnknown() {
	if (!_chatListMessage.has_value()) {
		return;
	}
	const auto was = *_chatListMessage;
	_chatListMessage = std::nullopt;
	if (const auto folder = this->folder()) {
		folder->oneListMessageChanged(was, nullptr);
	}
}

void History::requestChatListMessage() {
	const auto channel = peer->asChannel();
	if (channel && channel->isCommunity()) {
		// Communities have no own messages, the chats list row shows
		// a list of community chat names instead of a last message.
		if (!lastMessageKnown()) {
			setLastMessage(nullptr);
		}
		if (!chatListMessageKnown()) {
			setChatListMessage(nullptr);
		}
		return;
	}
	if (!lastMessageKnown()) {
		owner().histories().requestDialogEntry(this, [=] {
			requestChatListMessage();
		});
		return;
	} else if (chatListMessageKnown()) {
		return;
	}
	setChatListMessageFromLast();
	if (!chatListMessageKnown()) {
		setFakeChatListMessage();
	}
}

void History::setFakeChatListMessage() {
	if (!(_flags & Flag::ResolveChatListMessage)) {
		if (!chatListTimeId()) {
			if (const auto last = lastMessage()) {
				setChatListTimeId(last->date());
			}
		}
		return;
	} else if (peer->isChat()) {
		// In chats we try to take the item before the 'last', which
		// is the empty-displayed migration message.
		owner().histories().requestFakeChatListMessage(this);
	} else if (const auto from = migrateFrom()) {
		// In megagroups we just try to use
		// the message from the original group.
		from->allowChatListMessageResolve();
		from->requestChatListMessage();
	}
}

void History::setFakeChatListMessageFrom(const MTPmessages_Messages &data) {
	if (!lastMessageKnown()) {
		requestChatListMessage();
		return;
	}
	const auto finalize = gsl::finally([&] {
		// Make sure that we have chatListMessage when we get out of here.
		if (!chatListMessageKnown()) {
			setChatListMessage(lastMessage());
		}
	});
	const auto last = lastMessage();
	if (!last || !last->isGroupMigrate()) {
		// Last message is good enough.
		return;
	}
	const auto other = data.match([&](
			const MTPDmessages_messagesNotModified &) {
		return static_cast<const MTPMessage*>(nullptr);
	}, [&](const auto &data) {
		for (const auto &message : data.vmessages().v) {
			const auto id = message.match([](const auto &data) {
				return data.vid().v;
			});
			if (id != last->id) {
				return &message;
			}
		}
		return static_cast<const MTPMessage*>(nullptr);
	});
	if (!other) {
		// Other (non equal to the last one) message not found.
		return;
	}
	const auto item = owner().addNewMessage(
		*other,
		MessageFlags(),
		NewMessageType::Existing);
	if (!item || item->isGroupMigrate()) {
		// Not better than the last one.
		return;
	}
	setChatListMessage(item);
}

void History::applyChatListGroup(
		PeerId dataPeerId,
		const MTPmessages_Messages &data) {
	if (!isEmpty()
		|| !_chatListMessage
		|| !*_chatListMessage
		|| (*_chatListMessage)->history() != this
		|| !_lastMessage
		|| !*_lastMessage
		|| dataPeerId != peer->id) {
		return;
	}
	// Apply loaded album as a last slice.
	const auto processMessages = [&](const MTPVector<MTPMessage> &messages) {
		auto items = std::vector<not_null<HistoryItem*>>();
		items.reserve(messages.v.size());
		for (const auto &message : messages.v) {
			const auto id = IdFromMessage(message);
			if (const auto message = owner().message(dataPeerId, id)) {
				items.push_back(message);
			}
		}
		if (!ranges::contains(items, not_null(*_lastMessage))
			|| !ranges::contains(items, not_null(*_chatListMessage))) {
			return;
		}
		_loadedAtBottom = true;
		ranges::sort(items, ranges::less{}, &HistoryItem::id);
		addCreatedOlderSlice(items);
		checkLocalMessages();
		checkLastMessage();
	};
	data.match([&](const MTPDmessages_messagesNotModified &) {
	}, [&](const auto &data) {
		processMessages(data.vmessages());
	});
}

HistoryItem *History::lastMessage() const {
	return _lastMessage.value_or(nullptr);
}

bool History::lastMessageKnown() const {
	return _lastMessage.has_value();
}

HistoryItem *History::lastServerMessage() const {
	return _lastServerMessage.value_or(nullptr);
}

bool History::lastServerMessageKnown() const {
	return _lastServerMessage.has_value();
}

void History::updateChatListExistence() {
	Entry::updateChatListExistence();
}

bool History::useTopPromotion() const {
	if (!isTopPromoted()) {
		return false;
	} else if (const auto channel = peer->asChannel()) {
		return !isPinnedDialog(FilterId()) && !channel->amIn();
	} else if (const auto user = peer->asUser()) {
		return !isPinnedDialog(FilterId()) && user->isBot() && isEmpty();
	}
	return false;
}

int History::fixedOnTopIndex() const {
	return useTopPromotion() ? kTopPromotionFixOnTopIndex : 0;
}

bool History::trackUnreadMessages() const {
	if (const auto channel = peer->asChannel()) {
		return channel->amIn();
	}
	return true;
}

bool History::shouldBeInChatList() const {
	if (peer->migrateTo() || !folderKnown()) {
		return false;
	} else if (const auto community = peer->asChannel()
		; community && community->isCommunity()) {
		return !(community->flags() & ChannelDataFlag::Forbidden)
			&& !community->haveLeft()
			&& (community->flags() & ChannelDataFlag::CommunityCollapsed);
	} else if (const auto broadcast = peer->asChannel()
		; broadcast && broadcast->inNews()) {
		return false;
	} else if (peer->isSecretChat()) {
		return owner().chatsListLoaded()
			|| (session().api().initialDialogs().current()
				== ApiWrap::InitialDialogs::FirstPage);
	} else if (isPinnedDialog(FilterId())) {
		return true;
	} else if (const auto channel = peer->asChannel()) {
		if (!channel->amIn()) {
			return isTopPromoted();
		}
	} else if (const auto chat = peer->asChat()) {
		return chat->amIn()
			|| !lastMessageKnown()
			|| (lastMessage() != nullptr);
	} else if (const auto user = peer->asUser()) {
		if (user->isBot() && isTopPromoted()) {
			return true;
		}
	}
	const auto last = lastMessage();
	return !lastMessageKnown()
		|| (last != nullptr && !isNewPeerMessage(last));
}

bool History::isNewPeerMessage(not_null<HistoryItem*> item) const {
	return (item == _newPeerPhotoChange) || (item == _newPeerNameChange);
}

void History::unknownMessageDeleted(MsgId messageId) {
	LOG(("History::unknownMessageDeleted. Peer ID: %1, Message ID: %2.")
		.arg(peer->id.value & PeerId::kChatTypeMask)
		.arg(messageId.bare));
	rememberDeletedMessage(messageId);
	if (const auto hint = _topMessageHint.get()) {
		hint->unknownMessageDeleted(messageId);
	}
	if (_inboxReadBefore && messageId >= *_inboxReadBefore) {
		owner().histories().requestDialogEntry(this);
	}
}

void History::rememberDeletedMessage(MsgId messageId) {
	_deletedMessages[messageId] = base::unixtime::now();
}

bool History::isMessageDeleted(MsgId messageId) const {
	return _deletedMessages.contains(messageId);
}

bool History::isServerSideUnread(not_null<const HistoryItem*> item) const {
	Expects(item->isRegular());

	return item->out()
		? (!_outboxReadBefore || (item->id >= *_outboxReadBefore))
		: (!_inboxReadBefore || (item->id >= *_inboxReadBefore));
}

void History::applyDialog(
		Data::Folder *requestFolder,
		const MTPDdialog &data) {
	const auto folderId = data.vfolder_id();
	const auto folder = !folderId
		? requestFolder
		: folderId->v
		? owner().folder(folderId->v).get()
		: nullptr;
	applyDialogFields(
		folder,
		data.vunread_count().v,
		data.vread_inbox_max_id().v,
		data.vread_outbox_max_id().v);
	applyDialogTopMessage(data.vtop_message().v);
	setUnreadMark(data.is_unread_mark());
	peer->setSpamMarked(data.is_spam());
	unreadMentions().setCount(data.vunread_mentions_count().v);
	unreadReactions().setCount(data.vunread_reactions_count().v);
	const auto pollVotesCount = data.vunread_poll_votes_count().v;
	setUnreadPollVotesCount(pollVotesCount);
	unreadPollVotes().setCount(pollVotesCount);
	session().changes().historyUpdated(
		this,
		Data::HistoryUpdate::Flag::UnreadPollVotes);
	if (const auto channel = peer->asChannel()) {
		if (const auto pts = data.vpts()) {
			channel->ptsReceived(pts->v);
		}
		if (!channel->amCreator()) {
			const auto topMessageId = FullMsgId(
				channel->id,
				data.vtop_message().v);
			if (const auto item = owner().message(topMessageId)) {
				if (item->date() <= channel->date) {
					session().api().chatParticipants().requestSelf(channel);
				}
			}
		}
		channel->setViewAsMessagesFlag(data.is_view_forum_as_messages());
	}
	owner().notifySettings().apply(
		MTP_notifyPeer(data.vpeer()),
		data.vnotify_settings());

	const auto draft = data.vdraft();
	session().api().aiComposeStyles().apply(peer, draft);
	if (draft && draft->type() == mtpc_draftMessage) {
		Data::ApplyPeerCloudDraft(
			&session(),
			peer->id,
			MsgId(), // topicRootId
			PeerId(), // monoforumPeerId
			draft->c_draftMessage());
	}
	if (const auto ttl = data.vttl_period()) {
		peer->setMessagesTTL(ttl->v);
	}
	owner().histories().dialogEntryApplied(this);
}

void History::dialogEntryApplied() {
	if (!lastServerMessageKnown()) {
		setLastServerMessage(nullptr);
	} else if (!lastMessageKnown()) {
		setLastMessage(nullptr);
	}
	if (peer->migrateTo()) {
		return;
	} else if (!chatListMessageKnown()) {
		requestChatListMessage();
		return;
	}
	if (!chatListMessage()) {
		clear(ClearType::Unload, true);
		addNewerSlice(QVector<MTPMessage>());
		addOlderSlice(QVector<MTPMessage>());
		if (const auto channel = peer->asChannel()) {
			const auto inviter = channel->inviter;
			if (inviter && channel->amIn() && owner().userLoaded(inviter)) {
				insertJoinedMessage();
			}
		}
		return;
	}

	if (chatListTimeId() != 0 && loadedAtBottom()) {
		if (const auto channel = peer->asChannel()) {
			const auto inviter = channel->inviter;
			if (inviter
				&& chatListTimeId() <= channel->inviteDate
				&& channel->amIn()
				&& owner().userLoaded(inviter)) {
				insertJoinedMessage();
			}
		}
	}
}

void History::cacheTopPromotion(
		bool promoted,
		const QString &type,
		const QString &message) {
	const auto changed = (isTopPromoted() != promoted);
	cacheTopPromoted(promoted);
	if (topPromotionType() != type || _topPromotedMessage != message) {
		_topPromotedType = type;
		_topPromotedMessage = message;
		cloudDraftTextCache().clear();
	} else if (changed) {
		cloudDraftTextCache().clear();
	}
}

QStringView History::topPromotionType() const {
	return topPromotionAboutShown()
		? QStringView(_topPromotedType).mid(5)
		: QStringView(_topPromotedType);
}

bool History::topPromotionAboutShown() const {
	return _topPromotedType.startsWith("seen^");
}

void History::markTopPromotionAboutShown() {
	if (!topPromotionAboutShown()) {
		_topPromotedType = "seen^" + _topPromotedType;
	}
}

QString History::topPromotionMessage() const {
	return _topPromotedMessage;
}

bool History::clearUnreadOnClientSide() const {
	if (!session().supportMode()) {
		return false;
	}
	if (const auto user = peer->asUser()) {
		if (user->isInaccessible()) {
			return true;
		}
	}
	return false;
}

bool History::skipUnreadUpdate() const {
	return clearUnreadOnClientSide();
}

void History::applyDialogFields(
		Data::Folder *folder,
		int unreadCount,
		MsgId maxInboxRead,
		MsgId maxOutboxRead) {
	if (folder) {
		setFolder(folder);
	} else {
		clearFolder();
	}
	if (!skipUnreadUpdate()
		&& maxInboxRead + 1 >= _inboxReadBefore.value_or(1)) {
		setUnreadCount(unreadCount);
		setInboxReadTill(maxInboxRead);
		if (_pendingReadTill && maxInboxRead >= _pendingReadTill) {
			setPendingReadTill(0);
		}
	}
	setOutboxReadTill(maxOutboxRead);
}

void History::applyDialogTopMessage(MsgId topMessageId) {
	if (topMessageId) {
		const auto itemId = FullMsgId(peer->id, topMessageId);
		if (const auto item = owner().message(itemId)) {
			setLastServerMessage(item);
		} else {
			setLastServerMessage(nullptr);
		}
	} else {
		setLastServerMessage(nullptr);
	}
	if (clearUnreadOnClientSide()) {
		setUnreadCount(0);
		if (const auto last = lastMessage()) {
			setInboxReadTill(last->id);
		}
	}
}

void History::tryMarkForumIntervalRead(
		MsgId wasInboxReadBefore,
		MsgId nowInboxReadBefore) {
	if (!isForum()
		|| !peer->useSubsectionTabs()
		|| (nowInboxReadBefore <= wasInboxReadBefore)) {
		return;
	} else if (loadedAtBottom() && nowInboxReadBefore >= minMsgId()) {
		// Count for each sublist how many messages are still not read.
		auto counts = base::flat_map<not_null<Data::ForumTopic*>, int>();
		for (const auto &block : blocks) {
			for (const auto &message : block->messages) {
				const auto item = message->data();
				if (!item->isRegular() || item->id < nowInboxReadBefore) {
					continue;
				}
				if (const auto topic = item->topic()) {
					++counts[topic];
				}
			}
		}
		if (const auto forum = peer->forum()) {
			forum->updateUnreadCounts(nowInboxReadBefore - 1, counts);
		}
	} else if (minMsgId() <= wasInboxReadBefore
		&& maxMsgId() >= nowInboxReadBefore) {
		// Count for each sublist how many messages were read.
		for (const auto &block : blocks) {
			for (const auto &message : block->messages) {
				const auto item = message->data();
				if (!item->isRegular() || item->id < wasInboxReadBefore) {
					continue;
				} else if (item->id >= nowInboxReadBefore) {
					break;
				}
				if (const auto topic = item->topic()) {
					const auto replies = topic->replies();
					const auto unread = replies->unreadCountCurrent();
					if (unread > 0) {
						replies->setInboxReadTill(item->id, unread - 1);
					}
				}
			}
		}
	} else {
		// We can't invalidate sublist unread counts here, because no read
		// request was yet sent to the server (so it can't return correct
		// values yet), we need to do that after we send read request.
		_flags |= Flag::MonoAndForumUnreadInvalidatePending;
	}
}

void History::tryMarkMonoforumIntervalRead(
		MsgId wasInboxReadBefore,
		MsgId nowInboxReadBefore) {
	if (!amMonoforumAdmin() || (nowInboxReadBefore <= wasInboxReadBefore)) {
		return;
	} else if (loadedAtBottom() && nowInboxReadBefore >= minMsgId()) {
		// Count for each sublist how many messages are still not read.
		auto counts = base::flat_map<not_null<Data::SavedSublist*>, int>();
		for (const auto &block : blocks) {
			for (const auto &message : block->messages) {
				const auto item = message->data();
				if (!item->isRegular() || item->id < nowInboxReadBefore) {
					continue;
				}
				if (const auto sublist = item->savedSublist()) {
					++counts[sublist];
				}
			}
		}
		if (const auto monoforum = peer->monoforum()) {
			monoforum->updateUnreadCounts(nowInboxReadBefore - 1, counts);
		}
	} else if (minMsgId() <= wasInboxReadBefore
		&& maxMsgId() >= nowInboxReadBefore) {
		// Count for each sublist how many messages were read.
		for (const auto &block : blocks) {
			for (const auto &message : block->messages) {
				const auto item = message->data();
				if (!item->isRegular() || item->id < wasInboxReadBefore) {
					continue;
				} else if (item->id >= nowInboxReadBefore) {
					break;
				}
				if (const auto sublist = item->savedSublist()) {
					const auto unread = sublist->unreadCountCurrent();
					if (unread > 0) {
						sublist->setInboxReadTill(item->id, unread - 1);
					}
				}
			}
		}
	} else {
		// We can't invalidate sublist unread counts here, because no read
		// request was yet sent to the server (so it can't return correct
		// values yet), we need to do that after we send read request.
		_flags |= Flag::MonoAndForumUnreadInvalidatePending;
	}
}

void History::validateMonoAndForumUnread(MsgId readTillId) {
	if (!(_flags & Flag::MonoAndForumUnreadInvalidatePending)) {
		return;
	}
	_flags &= ~Flag::MonoAndForumUnreadInvalidatePending;
	if (isForum()) {
		if (const auto forum = peer->forum()) {
			forum->markUnreadCountsUnknown(readTillId);
		}
	} else if (amMonoforumAdmin()) {
		if (const auto monoforum = peer->monoforum()) {
			monoforum->markUnreadCountsUnknown(readTillId);
		}
	}
}

void History::setInboxReadTill(MsgId upTo) {
	if (_inboxReadBefore) {
		tryMarkForumIntervalRead(*_inboxReadBefore, upTo + 1);
		tryMarkMonoforumIntervalRead(*_inboxReadBefore, upTo + 1);
		accumulate_max(*_inboxReadBefore, upTo + 1);
	} else {
		_inboxReadBefore = upTo + 1;
		for (const auto &item : _items) {
			item->applyEffectWatchedOnUnreadKnown();
		}
	}
}

void History::setOutboxReadTill(MsgId upTo) {
	if (_outboxReadBefore) {
		accumulate_max(*_outboxReadBefore, upTo + 1);
	} else {
		_outboxReadBefore = upTo + 1;
	}
}

MsgId History::minMsgId() const {
	for (const auto &block : blocks) {
		for (const auto &message : block->messages) {
			const auto item = message->data();
			if (item->isRegular()) {
				return item->id;
			}
		}
	}
	return 0;
}

MsgId History::maxMsgId() const {
	for (const auto &block : ranges::views::reverse(blocks)) {
		for (const auto &message : ranges::views::reverse(block->messages)) {
			const auto item = message->data();
			if (item->isRegular()) {
				return item->id;
			}
		}
	}
	return 0;
}

MsgId History::msgIdForRead() const {
	const auto last = lastMessage();
	const auto result = (last && last->isRegular())
		? last->id
		: MsgId(0);
	return loadedAtBottom()
		? std::max(result, maxMsgId())
		: result;
}

HistoryItem *History::lastEditableMessage() const {
	if (!loadedAtBottom()) {
		return nullptr;
	}
	const auto now = base::unixtime::now();
	for (const auto &block : ranges::views::reverse(blocks)) {
		for (const auto &message : ranges::views::reverse(block->messages)) {
			const auto item = message->data();
			if (item->allowsEdit(now)) {
				return owner().groups().findItemToEdit(item);
			}
		}
	}
	return nullptr;
}

void History::resizeToWidth(int newWidth) {
	using Request = HistoryBlock::ResizeRequest;
	const auto request = (_flags & Flag::PendingAllItemsResize)
		? Request::ReinitAll
		: (_width != newWidth)
		? Request::ResizeAll
		: Request::ResizePending;
	if (request == Request::ResizePending && !hasPendingResizedItems()) {
		return;
	}
	_flags &= ~(Flag::HasPendingResizedItems | Flag::PendingAllItemsResize);

	_width = newWidth;
	int y = 0;
	for (const auto &block : blocks) {
		block->setY(y);
		y += block->resizeGetHeight(newWidth, request);
	}
	_height = y;
}

void History::forceFullResize() {
	_width = 0;
	_flags |= Flag::HasPendingResizedItems;
}

Data::Thread *History::threadFor(MsgId topicRootId, PeerId monoforumPeerId) {
	return topicRootId
		? peer->forumTopicFor(topicRootId)
		: monoforumPeerId
		? peer->monoforumSublistFor(monoforumPeerId)
		: static_cast<Data::Thread*>(this);
}

const Data::Thread *History::threadFor(
		MsgId topicRootId,
		PeerId monoforumPeerId) const {
	return const_cast<History*>(this)->threadFor(
		topicRootId,
		monoforumPeerId);
}

void History::forumChanged(Data::Forum *old) {
	if (inChatList()) {
		notifyUnreadStateChange(old
			? AdjustedForumUnreadState(
				old->topicsList()->visibleUnreadState())
			: computeUnreadState());
	}

	if (const auto forum = peer->forum()) {
		_flags |= Flag::IsForum;

		forum->topicsList()->visibleUnreadStateValue(
		) | rpl::combine_previous(
		) | rpl::filter([=] {
			return (_flags & Flag::IsForum) && inChatList();
		}) | rpl::on_next([=](
				const Dialogs::UnreadState &old,
				const Dialogs::UnreadState &) {
			notifyUnreadStateChange(AdjustedForumUnreadState(old));
		}, forum->lifetime());

		forum->chatsListChanges(
		) | rpl::on_next([=] {
			updateChatListEntry();
		}, forum->lifetime());
	} else {
		_flags &= ~Flag::IsForum;
	}
	if (cloudDraft(MsgId(), PeerId()) || voiceDraftDate()) {
		updateChatListSortPosition();
	}
	_flags |= Flag::PendingAllItemsResize;
}

bool History::isForum() const {
	return (_flags & Flag::IsForum);
}

void History::monoforumChanged(Data::SavedMessages *old) {
	if (inChatList()) {
		notifyUnreadStateChange(old
			? AdjustedForumUnreadState(
				withMyMuted(old->chatsList()->visibleUnreadState()))
			: computeUnreadState());
	}

	if (const auto monoforum = peer->monoforum()) {
		_flags |= Flag::IsMonoforumAdmin;

		monoforum->chatsList()->visibleUnreadStateValue(
		) | rpl::combine_previous(
		) | rpl::filter([=] {
			return (_flags & Flag::IsMonoforumAdmin) && inChatList();
		}) | rpl::on_next([=](
				const Dialogs::UnreadState &old,
				const Dialogs::UnreadState &) {
			notifyUnreadStateChange(
				AdjustedForumUnreadState(withMyMuted(old)));
		}, monoforum->lifetime());

		monoforum->chatsListChanges(
		) | rpl::on_next([=] {
			updateChatListEntry();
		}, monoforum->lifetime());
	} else {
		_flags &= ~Flag::IsMonoforumAdmin;
	}
	if (cloudDraft(MsgId(), PeerId()) || voiceDraftDate()) {
		updateChatListSortPosition();
	}
	_flags |= Flag::PendingAllItemsResize;
}

bool History::amMonoforumAdmin() const {
	return (_flags & Flag::IsMonoforumAdmin);
}

bool History::suggestDraftAllowed() const {
	return peer->isMonoforum() && !peer->amMonoforumAdmin();
}

bool History::hasForumThreadBars() const {
	if (amMonoforumAdmin()) {
		return true;
	}
	return peer->useSubsectionTabs();
}

void History::forumTabsChanged(bool forumTabs) {
	for (auto &block : blocks) {
		for (auto &view : block->messages) {
			view->setPendingResize();
			if (forumTabs || view->Has<HistoryView::ForumThreadBar>()) {
				view->previousInBlocksChanged();
			}
		}
	}
}

not_null<History*> History::migrateToOrMe() const {
	if (const auto to = peer->migrateTo()) {
		return owner().history(to);
	}
	// We could get it by owner().history(peer), but we optimize.
	return const_cast<History*>(this);
}

History *History::migrateFrom() const {
	if (const auto from = peer->migrateFrom()) {
		return owner().history(from);
	}
	return nullptr;
}

MsgRange History::rangeForDifferenceRequest() const {
	auto fromId = MsgId(0);
	auto toId = MsgId(0);
	for (const auto &block : blocks) {
		for (const auto &item : block->messages) {
			const auto id = item->data()->id;
			if (id > 0) {
				fromId = id;
				break;
			}
		}
		if (fromId) break;
	}
	if (fromId) {
		for (auto blockIndex = blocks.size(); blockIndex > 0;) {
			const auto &block = blocks[--blockIndex];
			for (auto itemIndex = block->messages.size(); itemIndex > 0;) {
				const auto id = block->messages[--itemIndex]->data()->id;
				if (id > 0) {
					toId = id;
					break;
				}
			}
			if (toId) break;
		}
		return { fromId, toId + 1 };
	}
	return MsgRange();
}

Data::HistoryMessages &History::messages() {
	if (!_messages) {
		_messages = std::make_unique<Data::HistoryMessages>();

		const auto max = maxMsgId();
		const auto from = loadedAtTop() ? 0 : minMsgId();
		const auto till = loadedAtBottom() ? ServerMaxMsgId : max;
		auto list = std::vector<MsgId>();
		list.reserve(std::min(
			int(_items.size()),
			int(blocks.size()) * kNewBlockEachMessage));
		auto sort = false;
		for (const auto &block : blocks) {
			for (const auto &view : block->messages) {
				const auto item = view->data();
				if (item->isRegular()) {
					const auto id = item->id;
					if (!list.empty() && list.back() >= id) {
						sort = true;
					}
					list.push_back(id);
				}
			}
		}
		if (sort) {
			ranges::sort(list);
		}
		if (max || (loadedAtTop() && loadedAtBottom())) {
			_messages->addSlice(std::move(list), { from, till }, {});
		}
	}
	return *_messages;
}

const Data::HistoryMessages &History::messages() const {
	return const_cast<History*>(this)->messages();
}

Data::HistoryMessages *History::maybeMessages() {
	return _messages.get();
}

HistoryItem *History::insertJoinedMessage() {
	const auto channel = peer->asChannel();
	if (!channel
		|| channel->isMonoforum()
		|| _joinedMessage
		|| !channel->amIn()
		|| (channel->isMegagroup()
			&& channel->mgInfo->joinedMessageFound)) {
		return _joinedMessage;
	}

	const auto inviter = (channel->inviter.bare > 0)
		? owner().userLoaded(channel->inviter)
		: nullptr;
	if (!inviter) {
		return nullptr;
	}

	if (peer->isMegagroup()
		&& peer->migrateFrom()
		&& !blocks.empty()
		&& blocks.front()->messages.front()->data()->id == 1) {
		channel->mgInfo->joinedMessageFound = true;
		return nullptr;
	}

	_joinedMessage = GenerateJoinedMessage(
		this,
		channel->inviteDate,
		inviter,
		channel->inviteViaRequest);
	insertMessageToBlocks(_joinedMessage);
	return _joinedMessage;
}

void History::checkNewPeerMessages() {
	if (!loadedAtTop()) {
		return;
	}
	const auto user = peer->asUser();
	if (!user) {
		return;
	}
	const auto photo = user->photoChangeDate();
	const auto name = user->nameChangeDate();
	if (!photo && _newPeerPhotoChange) {
		_newPeerPhotoChange->destroy();
	}
	if (!name && _newPeerNameChange) {
		_newPeerNameChange->destroy();
	}
	if ((!photo || _newPeerPhotoChange) && (!name || _newPeerNameChange)) {
		return;
	}

	const auto when = [](TimeId date) {
		const auto now = base::unixtime::now();
		const auto passed = now - date;
		if (passed < 3600) {
			return tr::lng_new_contact_updated_now(tr::now);
		} else if (passed < 24 * 3600) {
			return tr::lng_new_contact_updated_hours(
				tr::now,
				lt_count,
				(passed / 3600));
		} else if (passed < 60 * 24 * 3600) {
			return tr::lng_new_contact_updated_days(
				tr::now,
				lt_count,
				(passed / (24 * 3600)));
		}
		return tr::lng_new_contact_updated_months(
			tr::now,
			lt_count,
			(passed / (30 * 24 * 3600)));
	};

	auto firstDate = TimeId();
	for (const auto &block : blocks) {
		for (const auto &message : block->messages) {
			const auto item = message->data();
			if (item != _newPeerPhotoChange && item != _newPeerNameChange) {
				firstDate = item->date();
				break;
			}
		}
		if (firstDate) {
			break;
		}
	}
	if (!firstDate) {
		firstDate = base::unixtime::serialize(
			QDateTime(QDate(2013, 8, 1), QTime(0, 0)));
	}
	const auto add = [&](tr::phrase<lngtag_when> phrase, TimeId date) {
		const auto result = makeMessage({
			.id = owner().nextLocalMessageId(),
			.flags = MessageFlag::Local | MessageFlag::HideDisplayDate,
			.date = (--firstDate),
		}, PreparedServiceText{ TextWithEntities{
			phrase(tr::now, lt_when, when(date)),
		} });
		insertMessageToBlocks(result);
		return result;
	};

	if (photo && !_newPeerPhotoChange) {
		_newPeerPhotoChange = add(tr::lng_new_contact_updated_photo, photo);
	}
	if (name && !_newPeerNameChange) {
		_newPeerNameChange = add(tr::lng_new_contact_updated_name, name);
	}
	updateChatListExistence();
}

void History::insertMessageToBlocks(not_null<HistoryItem*> item) {
	Expects(item->mainView() == nullptr);

	if (isEmpty()) {
		addNewToBack(item, false);
		return;
	}

	const auto itemDate = item->date();
	for (auto blockIndex = blocks.size(); blockIndex > 0;) {
		const auto &block = blocks[--blockIndex];
		for (auto itemIndex = block->messages.size(); itemIndex > 0;) {
			if (block->messages[--itemIndex]->data()->date() <= itemDate) {
				++itemIndex;
				addNewInTheMiddle(item, blockIndex, itemIndex);
				const auto lastDate = chatListTimeId();
				if (!lastDate || itemDate >= lastDate) {
					setLastMessage(item);
					owner().notifyHistoryChangeDelayed(this);
				}
				return;
			}
		}
	}

	startBuildingFrontBlock();
	addItemToBlock(item);
	finishBuildingFrontBlock();
}

void History::checkLocalMessages() {
	if (isEmpty() && (!loadedAtTop() || !loadedAtBottom())) {
		return;
	}
	const auto firstDate = loadedAtTop()
		? 0
		: blocks.front()->messages.front()->data()->date();
	const auto lastDate = loadedAtBottom()
		? std::numeric_limits<TimeId>::max()
		: blocks.back()->messages.back()->data()->date();
	const auto goodDate = [&](TimeId date) {
		return (date >= firstDate && date < lastDate);
	};
	for (const auto &item : _clientSideMessages) {
		if (!item->mainView() && goodDate(item->date())) {
			insertMessageToBlocks(item);
		}
	}
	if (peer->isChannel()
		&& !_joinedMessage
		&& peer->asChannel()->inviter
		&& goodDate(peer->asChannel()->inviteDate)) {
		insertJoinedMessage();
	} else {
		checkNewPeerMessages();
	}
}

HistoryStreamedDrafts &History::streamedDrafts() {
	if (!_streamedDrafts) {
		_streamedDrafts = std::make_unique<HistoryStreamedDrafts>(this);
	}
	return *_streamedDrafts;
}

HistoryStreamedDrafts *History::streamedDraftsIfExists() const {
	return _streamedDrafts.get();
}

HistoryItem *History::joinedMessageInstance() const {
	return _joinedMessage;
}

void History::removeJoinedMessage() {
	if (_joinedMessage) {
		_joinedMessage->destroy();
	}
}

void History::reactionsEnabledChanged(bool enabled) {
	if (!enabled) {
		for (const auto &item : _items) {
			item->updateReactions(nullptr);
		}
	} else {
		for (const auto &item : _items) {
			item->updateReactionsUnknown();
		}
	}
}

bool History::isEmpty() const {
	return blocks.empty();
}

bool History::isDisplayedEmpty() const {
	if (!loadedAtTop() || !loadedAtBottom()) {
		return false;
	}
	const auto first = findFirstNonEmpty();
	if (!first) {
		return true;
	}
	const auto chat = peer->asChat();
	if (!chat || !chat->amCreator()) {
		return false;
	}

	// For legacy chats we want to show the chat with only
	// messages about you creating the group and maybe about you
	// changing the group photo as an empty chat with
	// a nice information about the group features.
	if (nonEmptyCountMoreThan(2)) {
		return false;
	}
	const auto isChangePhoto = [](not_null<HistoryItem*> item) {
		if (const auto media = item->media()) {
			return (media->photo() != nullptr) && item->isService();
		}
		return false;
	};
	const auto last = findLastNonEmpty();
	if (first == last) {
		return first->data()->isGroupEssential()
			|| isChangePhoto(first->data());
	}
	return first->data()->isGroupEssential() && isChangePhoto(last->data());
}

auto History::findFirstNonEmpty() const -> Element* {
	for (const auto &block : blocks) {
		for (const auto &element : block->messages) {
			if (!element->data()->isEmpty()) {
				return element.get();
			}
		}
	}
	return nullptr;
}

auto History::findFirstDisplayed() const -> Element* {
	for (const auto &block : blocks) {
		for (const auto &element : block->messages) {
			if (!element->data()->isEmpty() && !element->isHidden()) {
				return element.get();
			}
		}
	}
	return nullptr;
}

auto History::findLastNonEmpty() const -> Element* {
	for (const auto &block : ranges::views::reverse(blocks)) {
		for (const auto &element : ranges::views::reverse(block->messages)) {
			if (!element->data()->isEmpty()) {
				return element.get();
			}
		}
	}
	return nullptr;
}

auto History::findLastDisplayed() const -> Element* {
	for (const auto &block : ranges::views::reverse(blocks)) {
		for (const auto &element : ranges::views::reverse(block->messages)) {
			if (!element->data()->isEmpty() && !element->isHidden()) {
				return element.get();
			}
		}
	}
	return nullptr;
}

bool History::nonEmptyCountMoreThan(int count) const {
	Expects(count >= 0);

	for (const auto &block : blocks) {
		for (const auto &element : block->messages) {
			if (!element->data()->isEmpty()) {
				if (!count--) {
					return true;
				}
			}
		}
	}
	return false;
}

bool History::hasOrphanMediaGroupPart() const {
	if (peer->isSecretChat()) {
		return false;
	} else if (loadedAtTop() || !loadedAtBottom()) {
		return false;
	} else if (blocks.size() != 1) {
		return false;
	} else if (blocks.front()->messages.size() != 1) {
		return false;
	}
	const auto last = blocks.front()->messages.front()->data();
	return last->groupId() != MessageGroupId();
}

std::vector<MsgId> History::collectMessagesFromParticipantToDelete(
		not_null<PeerData*> participant) const {
	auto result = std::vector<MsgId>();
	for (const auto &item : _items) {
		if (item->isRegular()
			&& item->from() == participant
			&& item->canDelete()) {
			result.push_back(item->id);
		}
	}
	return result;
}

void History::clear(ClearType type, bool markEmpty) {
	_unreadBarView = nullptr;
	_firstUnreadView = nullptr;
	removeJoinedMessage();
	base::take(_streamedDrafts);

	forgetScrollState();
	blocks.clear();
	owner().notifyHistoryUnloaded(this);
	lastKeyboardInited = false;
	if (type == ClearType::Unload) {
		_loadedAtTop = _loadedAtBottom = markEmpty;
	} else {
		// Leave the 'sending' messages in local messages.
		auto local = std::vector<not_null<HistoryItem*>>();
		local.reserve(_clientSideMessages.size());
		for (const auto &item : _clientSideMessages) {
			if (!item->isSending()) {
				local.push_back(item);
			}
		}
		if (!local.empty()) {
			owner().notifyItemsAboutToBeDestroyed(local);
		}
		for (const auto &item : local) {
			item->destroy();
		}
		clearNotifications();
		owner().notifyHistoryCleared(this);
		if (unreadCountKnown()) {
			setUnreadCount(0);
		}
		if (type == ClearType::DeleteChat) {
			setLastServerMessage(nullptr);
		} else if (_lastMessage && *_lastMessage) {
			if ((*_lastMessage)->isRegular()) {
				owner().scheduleItemPhotoCacheClear(*_lastMessage);
				(*_lastMessage)->applyEditionToHistoryCleared();
			} else {
				_lastMessage = std::nullopt;
			}
		}
		const auto tillId = (_lastMessage
			&& (*_lastMessage)
			&& (*_lastMessage)->isRegular())
			? (*_lastMessage)->id
			: MsgId(std::numeric_limits<int64>::max());
		clearUpTill(tillId);
		if (blocks.empty() && _lastMessage && *_lastMessage) {
			addItemToBlock(*_lastMessage);
		}
		_loadedAtTop = _loadedAtBottom = _lastMessage.has_value();
		clearSharedMedia();
		if (const auto messages = _messages.get()) {
			messages->removeAll();
		}
		clearLastKeyboard();
		clearTopMessageHint();
	}

	if (const auto chat = peer->asChat()) {
		chat->lastAuthors.clear();
		chat->markupSenders.clear();
	} else if (const auto channel = peer->asMegagroup()) {
		channel->mgInfo->markupSenders.clear();
	}

	owner().notifyHistoryChangeDelayed(this);
	owner().sendHistoryChangeNotifications();
}

void History::clearUpTill(MsgId availableMinId) {
	Tgw::ClearHistoryStorage(this, availableMinId);
	if (const auto hint = _topMessageHint.get()) {
		hint->clearedUpTill(availableMinId);
	}
	auto remove = std::vector<not_null<HistoryItem*>>();
	remove.reserve(_items.size());
	for (const auto &item : _items) {
		const auto itemId = item->id;
		if (!item->isRegular()) {
			continue;
		} else if (itemId == availableMinId) {
			Tgw::DeleteMessageStorage(item.get());
			owner().scheduleItemPhotoCacheClear(item.get());
			item->applyEditionToHistoryCleared();
		} else if (itemId < availableMinId) {
			remove.push_back(item.get());
		}
	}
	if (!remove.empty()) {
		owner().notifyItemsAboutToBeDestroyed(remove);
	}
	for (const auto &item : remove) {
		item->destroy();
	}
	requestChatListMessage();
}

void History::applyGroupAdminChanges(const base::flat_set<UserId> &changes) {
	for (const auto &block : blocks) {
		for (const auto &message : block->messages) {
			message->applyGroupAdminChanges(changes);
		}
	}
}

void History::changedChatListPinHook() {
	session().changes().historyUpdated(this, UpdateFlag::IsPinned);
}

void History::removeBlock(not_null<HistoryBlock*> block) {
	Expects(block->messages.empty());

	if (_buildingFrontBlock && block == _buildingFrontBlock->block) {
		_buildingFrontBlock->block = nullptr;
	}

	int index = block->indexInHistory();
	blocks.erase(blocks.begin() + index);
	if (index < blocks.size()) {
		for (int i = index, l = blocks.size(); i < l; ++i) {
			blocks[i]->setIndexInHistory(i);
		}
		blocks[index]->messages.front()->previousInBlocksChanged();
	} else if (!blocks.empty() && !blocks.back()->messages.empty()) {
		blocks.back()->messages.back()->nextInBlocksRemoved();
	}
}

void History::cacheTopPromoted(bool promoted) {
	if (isTopPromoted() == promoted) {
		return;
	} else if (promoted) {
		_flags |= Flag::IsTopPromoted;
	} else {
		_flags &= ~Flag::IsTopPromoted;
	}
	updateChatListSortPosition();
	updateChatListEntry();
	if (!isTopPromoted()) {
		updateChatListExistence();
	}
}

bool History::isTopPromoted() const {
	return (_flags & Flag::IsTopPromoted);
}

void History::translateOfferFrom(LanguageId id) {
	if (!id) {
		if (translatedTo()) {
			_translation->offerFrom(id);
		} else if (_translation) {
			_translation = nullptr;
			session().changes().historyUpdated(
				this,
				UpdateFlag::TranslateFrom);
		}
	} else if (!_translation) {
		_translation = std::make_unique<HistoryTranslation>(this, id);
		using Flag = PeerData::TranslationFlag;
		if (peer->autoTranslation()
			&& (peer->translationFlag() == Flag::Enabled)) {
			translateTo(Core::App().settings().translateTo());
		}
	} else {
		_translation->offerFrom(id);
	}
}

LanguageId History::translateOfferedFrom() const {
	return _newsTranslation
		? _newsTranslation->from
		: _translation
		? _translation->offeredFrom()
		: LanguageId();
}

void History::translateTo(LanguageId id) {
	if (_newsTranslation || !_translation) {
		return;
	} else if (!id && !translateOfferedFrom()) {
		_translation = nullptr;
		session().changes().historyUpdated(this, UpdateFlag::TranslatedTo);
	} else {
		_translation->translateTo(id);
	}
}

LanguageId History::translatedTo() const {
	return _newsTranslation
		? ((_newsTranslation->found && !_translateTurnedOff)
			? newsTranslateTo()
			: LanguageId())
		: _translation
		? _translation->translatedTo()
		: LanguageId();
}

HistoryTranslation *History::translation() const {
	return _translation.get();
}

void History::refreshHiddenLinksItems() {
	auto refresh = base::flat_set<FullMsgId>();
	for (const auto &item : _items) {
		if (item->hasHiddenLinks()) {
			refresh.emplace(item->fullId());
		}
	}
	const auto owner = &this->owner();
	for (const auto &id : refresh) {
		if (const auto item = owner->message(id)) {
			item->setHasHiddenLinks(false);
			item->updateDependentServiceText();
			owner->requestItemViewRefresh(item);
		}
	}
}

HistoryBlock::HistoryBlock(not_null<History*> history)
: _history(history) {
}

int HistoryBlock::resizeGetHeight(int newWidth, ResizeRequest request) {
	auto y = 0;
	if (request == ResizeRequest::ReinitAll) {
		for (const auto &message : messages) {
			message->setY(y);
			message->initDimensions();
			y += message->resizeGetHeight(newWidth);
		}
	} else if (request == ResizeRequest::ResizeAll) {
		for (const auto &message : messages) {
			message->setY(y);
			y += message->resizeGetHeight(newWidth);
		}
	} else {
		for (const auto &message : messages) {
			message->setY(y);
			y += message->pendingResize()
				? message->resizeGetHeight(newWidth)
				: message->height();
		}
	}
	_height = y;
	return _height;
}

void HistoryBlock::remove(
		not_null<Element*> view,
		Data::ViewRemovalReason reason) {
	Expects(view->block() == this);

	_history->owner().notifyViewAboutToBeRemoved(view, reason);
	_history->mainViewRemoved(this, view);

	const auto blockIndex = indexInHistory();
	const auto itemIndex = view->indexInBlock();
	const auto item = view->data();
	item->clearMainView();
	messages.erase(messages.begin() + itemIndex);
	for (auto i = itemIndex, l = int(messages.size()); i < l; ++i) {
		messages[i]->setIndexInBlock(i);
	}
	if (messages.empty()) {
		// Deletes this.
		_history->removeBlock(this);
	} else if (itemIndex < messages.size()) {
		messages[itemIndex]->previousInBlocksChanged();
	} else if (blockIndex + 1 < _history->blocks.size()) {
		_history->blocks[blockIndex + 1]->messages.front()->previousInBlocksChanged();
	} else if (!_history->blocks.empty() && !_history->blocks.back()->messages.empty()) {
		_history->blocks.back()->messages.back()->nextInBlocksRemoved();
	}
}

void HistoryBlock::refreshView(not_null<Element*> view) {
	Expects(view->block() == this);

	const auto item = view->data();
	auto refreshed = item->createView(
		_history->delegateMixin()->delegate(),
		view);

	auto blockIndex = indexInHistory();
	auto itemIndex = view->indexInBlock();
	_history->viewReplaced(view, refreshed.get());

	messages[itemIndex] = std::move(refreshed);
	messages[itemIndex]->attachToBlock(this, itemIndex);
	if (itemIndex + 1 < messages.size()) {
		messages[itemIndex + 1]->previousInBlocksChanged();
	} else if (blockIndex + 1 < _history->blocks.size()) {
		_history->blocks[blockIndex + 1]->messages.front()->previousInBlocksChanged();
	} else if (!_history->blocks.empty() && !_history->blocks.back()->messages.empty()) {
		_history->blocks.back()->messages.back()->nextInBlocksRemoved();
	}
}

HistoryBlock::~HistoryBlock() = default;
