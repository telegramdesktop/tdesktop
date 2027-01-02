/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/flags.h"
#include "base/flat_set.h"
#include "base/variant.h"
#include "data/data_drafts.h"
#include "data/data_peer.h"
#include "data/data_thread.h"
#include "data/data_types.h"
#include "history/view/history_view_send_action.h"
#include "spellcheck/spellcheck_types.h"

class QPainter;
class History;
class HistoryBlock;
class HistoryTranslation;
class HistoryItem;
struct HistoryItemCommonFields;
struct HistoryMessageMarkupData;
struct HistoryNewsTranslation;
class HistoryMainElementDelegateMixin;
class HistoryStreamedDrafts;
class HistoryTopMessageHint;

namespace Data {
struct Draft;
struct ComposeStash;
class CommunityInfo;
class Forum;
class Session;
class Folder;
class ChatFilter;
struct SponsoredFrom;
class SponsoredMessages;
class HistoryMessages;
class SavedMessages;
} // namespace Data

namespace Dialogs {
class Row;
class IndexedList;
} // namespace Dialogs

namespace HistoryView {
class Element;
} // namespace HistoryView

enum class NewMessageType {
	Unread,
	Last,
	Existing,
};

enum class NewAddType : uchar {
	Outgoing,
	RegularIncoming,
	StreamedDraftFinish,
};

class History final : public Data::Thread {
public:
	using Element = HistoryView::Element;

	History(not_null<Data::Session*> owner, PeerId peerId);
	~History();

	[[nodiscard]] not_null<History*> owningHistory() override {
		return this;
	}
	[[nodiscard]] Data::Thread *threadFor(
		MsgId topicRootId,
		PeerId monoforumPeerId);
	[[nodiscard]] const Data::Thread *threadFor(
		MsgId topicRootId,
		PeerId monoforumPeerId) const;

	[[nodiscard]] auto delegateMixin() const
			-> not_null<HistoryMainElementDelegateMixin*> {
		return _delegateMixin.get();
	}

	void forumChanged(Data::Forum *old);
	[[nodiscard]] bool isForum() const;

	void monoforumChanged(Data::SavedMessages *old);
	[[nodiscard]] bool amMonoforumAdmin() const;
	[[nodiscard]] bool suggestDraftAllowed() const;
	[[nodiscard]] bool hasForumThreadBars() const;
	void forumTabsChanged(bool forumTabs);

	[[nodiscard]] not_null<History*> migrateToOrMe() const;
	[[nodiscard]] History *migrateFrom() const;
	[[nodiscard]] MsgRange rangeForDifferenceRequest() const;

	[[nodiscard]] Data::HistoryMessages &messages();
	[[nodiscard]] const Data::HistoryMessages &messages() const;
	[[nodiscard]] Data::HistoryMessages *maybeMessages();
	void addReceivedToSharedMedia(const std::vector<MsgId> &ids);

	[[nodiscard]] HistoryStreamedDrafts &streamedDrafts();
	[[nodiscard]] HistoryStreamedDrafts *streamedDraftsIfExists() const;

	[[nodiscard]] HistoryItem *joinedMessageInstance() const;
	void checkLocalMessages();
	void removeJoinedMessage();

	void reactionsEnabledChanged(bool enabled);

	[[nodiscard]] bool isEmpty() const;
	[[nodiscard]] bool isDisplayedEmpty() const;
	[[nodiscard]] Element *findFirstNonEmpty() const;
	[[nodiscard]] Element *findFirstDisplayed() const;
	[[nodiscard]] Element *findLastNonEmpty() const;
	[[nodiscard]] Element *findLastDisplayed() const;
	[[nodiscard]] bool hasOrphanMediaGroupPart() const;
	[[nodiscard]] std::vector<MsgId> collectMessagesFromParticipantToDelete(
		not_null<PeerData*> participant) const;

	enum class ClearType {
		Unload,
		DeleteChat,
		ClearHistory,
	};
	void clear(ClearType type, bool markEmpty = false);
	void clearUpTill(MsgId availableMinId);

	void applyGroupAdminChanges(const base::flat_set<UserId> &changes);

	template <typename ...Args>
	not_null<HistoryItem*> makeMessage(MsgId id, Args &&...args) {
		return static_cast<HistoryItem*>(
			insertItem(
				std::make_unique<HistoryItem>(
					this,
					id,
					std::forward<Args>(args)...)).get());
	}
	template <typename ...Args>
	not_null<HistoryItem*> makeMessage(
			HistoryItemCommonFields &&fields,
			Args &&...args) {
		return static_cast<HistoryItem*>(
			insertItem(
				std::make_unique<HistoryItem>(
					this,
					std::move(fields),
					std::forward<Args>(args)...)).get());
	}

	void destroyMessage(not_null<HistoryItem*> item);
	void destroyMessagesByDates(TimeId minDate, TimeId maxDate);
	void destroyMessagesByTopic(MsgId topicRootId);
	void destroyMessagesBySublist(
		not_null<PeerData*> sublistPeer,
		MsgId tillId = 0);

	void unpinMessagesFor(MsgId topicRootId, PeerId monoforumPeerId);

	not_null<HistoryItem*> addNewMessage(
		MsgId id,
		const MTPMessage &message,
		MessageFlags localFlags,
		NewMessageType type);

	not_null<HistoryItem*> addNewLocalMessage(
		HistoryItemCommonFields &&fields,
		const TextWithEntities &text,
		const MTPMessageMedia &media);
	not_null<HistoryItem*> addNewLocalMessage(
		HistoryItemCommonFields &&fields,
		not_null<HistoryItem*> forwardOriginal);
	not_null<HistoryItem*> addNewLocalMessage(
		HistoryItemCommonFields &&fields,
		not_null<DocumentData*> document,
		const TextWithEntities &caption);
	not_null<HistoryItem*> addNewLocalMessage(
		HistoryItemCommonFields &&fields,
		not_null<PhotoData*> photo,
		const TextWithEntities &caption);
	not_null<HistoryItem*> addNewLocalMessage(
		HistoryItemCommonFields &&fields,
		not_null<GameData*> game);
	not_null<HistoryItem*> addNewLocalMessage(not_null<HistoryItem*> item);

	void addCreatedOlderLocalSlice(
		const std::vector<not_null<HistoryItem*>> &items);
	void addCreatedLocalSliceBefore(
		MsgId beforeId,
		const std::vector<not_null<HistoryItem*>> &items);
	void addCreatedLocalMessage(not_null<HistoryItem*> item);

	not_null<HistoryItem*> addSponsoredMessage(
		MsgId id,
		Data::SponsoredFrom from,
		const TextWithEntities &textWithEntities); // sponsored

	// Used only internally and for channel admin log.
	not_null<HistoryItem*> createItem(
		MsgId id,
		const MTPMessage &message,
		MessageFlags localFlags,
		bool detachExistingItem = false,
		bool newMessage = false);
	std::vector<not_null<HistoryItem*>> createItems(
		const QVector<MTPMessage> &data);

	void addOlderSlice(const QVector<MTPMessage> &slice);
	void addNewerSlice(const QVector<MTPMessage> &slice);

	void newItemAdded(not_null<HistoryItem*> item, NewAddType type);

	void registerClientSideMessage(not_null<HistoryItem*> item);
	void unregisterClientSideMessage(not_null<HistoryItem*> item);
	[[nodiscard]] auto clientSideMessages()
		-> const base::flat_set<not_null<HistoryItem*>> &;
	[[nodiscard]] HistoryItem *latestSendingMessage() const;

	[[nodiscard]] bool readInboxTillNeedsRequest(MsgId tillId);
	void applyInboxReadUpdate(
		FolderId folderId,
		MsgId upTo,
		int stillUnread,
		int32 channelPts = 0);
	void inboxRead(MsgId upTo, std::optional<int> stillUnread = {});
	void inboxRead(not_null<const HistoryItem*> wasRead);
	void outboxRead(MsgId upTo);
	void outboxRead(not_null<const HistoryItem*> wasRead);
	[[nodiscard]] MsgId loadAroundId() const;
	[[nodiscard]] bool inboxReadTillKnown() const;
	[[nodiscard]] MsgId inboxReadTillId() const;
	[[nodiscard]] MsgId outboxReadTillId() const;

	[[nodiscard]] bool isServerSideUnread(
		not_null<const HistoryItem*> item) const override;

	[[nodiscard]] bool trackUnreadMessages() const;
	[[nodiscard]] int unreadCount() const;
	[[nodiscard]] bool unreadCountKnown() const;

	// Some old unread count is known, but we read history till some place.
	[[nodiscard]] bool unreadCountRefreshNeeded(MsgId readTillId) const;

	void setUnreadCount(int newUnreadCount, MsgId removedId = 0);
	[[nodiscard]] MsgId pendingReadTill() const;
	void setPendingReadTill(MsgId till);
	void setUnreadCountSuppressed(bool suppressed);
	void setUnreadMark(bool unread);
	void setFakeUnreadWhileOpened(bool enabled);
	[[nodiscard]] bool fakeUnreadWhileOpened() const;
	void setMuted(bool muted) override;
	void addUnreadBar();
	void destroyUnreadBar();
	[[nodiscard]] Element *unreadBar() const;
	void calculateFirstUnreadMessage();
	[[nodiscard]] Element *firstUnreadMessage() const;

	[[nodiscard]] bool loadedAtBottom() const; // last message is in the list
	void setNotLoadedAtBottom();
	[[nodiscard]] bool loadedAtTop() const; // nothing was added after loading history back
	void markLoadedAtTop();
	[[nodiscard]] bool hasGuestChatBotMessages() const;
	void setHasGuestChatBotMessages();
	[[nodiscard]] bool isReadyFor(MsgId msgId); // has messages for showing history at msgId
	void getReadyFor(MsgId msgId);

	[[nodiscard]] HistoryItem *lastMessage() const;
	[[nodiscard]] HistoryItem *lastServerMessage() const;
	[[nodiscard]] bool lastMessageKnown() const;
	[[nodiscard]] bool lastServerMessageKnown() const;
	void unknownMessageDeleted(MsgId messageId);
	void rememberDeletedMessage(MsgId messageId);
	[[nodiscard]] bool isMessageDeleted(MsgId messageId) const;
	void applyDialogTopMessage(MsgId topMessageId);
	[[nodiscard]] bool applyTopMessageHint(MsgId id, TimeId date);
	[[nodiscard]] bool topMessageHintActive(MsgId id) const;
	void topMessageHintLoaded(MsgId id, const MTPMessage *message);
	void clearTopMessageHint();
	[[nodiscard]] TimeId topMessageHintDate() const;
	void applyDialog(Data::Folder *requestFolder, const MTPDdialog &data);
	void applyPinnedUpdate(const MTPDupdateDialogPinned &data);
	void applyDialogFields(
		Data::Folder *folder,
		int unreadCount,
		MsgId maxInboxRead,
		MsgId maxOutboxRead);
	void dialogEntryApplied();

	void cacheTopPromotion(
		bool promoted,
		const QString &type,
		const QString &message);
	[[nodiscard]] QStringView topPromotionType() const;
	[[nodiscard]] QString topPromotionMessage() const;
	[[nodiscard]] bool topPromotionAboutShown() const;
	void markTopPromotionAboutShown();

	MsgId minMsgId() const;
	MsgId maxMsgId() const;
	MsgId msgIdForRead() const;
	HistoryItem *lastEditableMessage() const;

	void resizeToWidth(int newWidth);
	void forceFullResize();
	int height() const;

	void itemRemoved(not_null<HistoryItem*> item);
	void itemVanished(not_null<HistoryItem*> item);

	bool hasPendingResizedItems() const;
	void setHasPendingResizedItems();

	[[nodiscard]] auto sendActionPainter()
	-> HistoryView::SendActionPainter* override {
		return &_sendActionPainter;
	}

	void clearLastKeyboard();
	void setLastKeyboard(MsgId id, PeerId from);
	void initLastKeyboard(
		const std::vector<FullMsgId> &ids,
		bool clearOnMiss = true);
	void clearUnreadMentionsFor(MsgId topicRootId);
	void clearUnreadReactionsFor(
		MsgId topicRootId,
		Data::SavedSublist *sublist);
	void clearUnreadPollVotesFor(MsgId topicRootId);

	void setUnreadPollVotesCount(int count);

	Data::Draft *draft(Data::DraftKey key) const;
	void setDraft(Data::DraftKey key, std::unique_ptr<Data::Draft> &&draft);
	void clearDraft(Data::DraftKey key);

	[[nodiscard]] const Data::HistoryDrafts &draftsMap() const;
	void setDraftsMap(Data::HistoryDrafts &&map);

	Data::Draft *localDraft(
			MsgId topicRootId,
			PeerId monoforumPeerId) const {
		return draft(Data::DraftKey::Local(topicRootId, monoforumPeerId));
	}
	Data::Draft *localEditDraft(
			MsgId topicRootId,
			PeerId monoforumPeerId) const {
		return draft(
			Data::DraftKey::LocalEdit(topicRootId, monoforumPeerId));
	}
	Data::Draft *cloudDraft(
			MsgId topicRootId,
			PeerId monoforumPeerId) const {
		return draft(Data::DraftKey::Cloud(topicRootId, monoforumPeerId));
	}
	void setLocalDraft(std::unique_ptr<Data::Draft> &&draft) {
		setDraft(
			Data::DraftKey::Local(
				draft->reply.topicRootId,
				draft->reply.monoforumPeerId),
			std::move(draft));
	}
	void setLocalEditDraft(std::unique_ptr<Data::Draft> &&draft) {
		setDraft(
			Data::DraftKey::LocalEdit(
				draft->reply.topicRootId,
				draft->reply.monoforumPeerId),
			std::move(draft));
	}
	void setCloudDraft(std::unique_ptr<Data::Draft> &&draft) {
		setDraft(
			Data::DraftKey::Cloud(
				draft->reply.topicRootId,
				draft->reply.monoforumPeerId),
			std::move(draft));
	}
	void clearLocalDraft(
			MsgId topicRootId,
			PeerId monoforumPeerId) {
		clearDraft(Data::DraftKey::Local(topicRootId, monoforumPeerId));
	}
	void clearCloudDraft(
			MsgId topicRootId,
			PeerId monoforumPeerId) {
		clearDraft(Data::DraftKey::Cloud(topicRootId, monoforumPeerId));
	}
	void clearLocalEditDraft(
			MsgId topicRootId,
			PeerId monoforumPeerId) {
		clearDraft(Data::DraftKey::LocalEdit(topicRootId, monoforumPeerId));
	}
	void clearDrafts();
	Data::Draft *createCloudDraft(
		MsgId topicRootId,
		PeerId monoforumPeerId,
		const Data::Draft *fromDraft);
	[[nodiscard]] bool skipCloudDraftUpdate(
		MsgId topicRootId,
		PeerId monoforumPeerId,
		TimeId date) const;
	void startSavingCloudDraft(MsgId topicRootId, PeerId monoforumPeerId);
	void finishSavingCloudDraft(
		MsgId topicRootId,
		PeerId monoforumPeerId,
		TimeId savedAt);
	void takeLocalDraft(not_null<History*> from);
	void applyCloudDraft(MsgId topicRootId, PeerId monoforumPeerId);
	void draftSavedToCloud(MsgId topicRootId, PeerId monoforumPeerId);
	void requestChatListMessage();

	[[nodiscard]] const Data::ForwardDraft &forwardDraft(
		MsgId topicRootId,
		PeerId monoforumPeerId) const;
	[[nodiscard]] Data::ResolvedForwardDraft resolveForwardDraft(
		const Data::ForwardDraft &draft) const;
	[[nodiscard]] Data::ResolvedForwardDraft resolveForwardDraft(
		MsgId topicRootId,
		PeerId monoforumPeerId);
	void setForwardDraft(
		MsgId topicRootId,
		PeerId monoforumPeerId,
		Data::ForwardDraft &&draft);

	[[nodiscard]] Data::ComposeStash *composeStash(Data::DraftKey key) const;
	void setComposeStash(
		Data::DraftKey key,
		std::unique_ptr<Data::ComposeStash> stash);
	[[nodiscard]] std::unique_ptr<Data::ComposeStash> takeComposeStash(
		Data::DraftKey key);

	History *migrateSibling() const;
	[[nodiscard]] bool useTopPromotion() const;
	int fixedOnTopIndex() const override;
	void updateChatListExistence() override;
	bool shouldBeInChatList() const override;
	Dialogs::UnreadState chatListUnreadState() const override;
	Dialogs::BadgesState chatListBadgesState() const override;
	HistoryItem *chatListMessage() const override;
	bool chatListMessageKnown() const override;
	[[nodiscard]] HistoryItem *chatListPreviewMessage() const;
	[[nodiscard]] bool chatListPreviewMessageUnread(
		not_null<const HistoryItem*> item);
	const QString &chatListName() const override;
	const QString &chatListNameSortKey() const override;
	int chatListNameVersion() const override;
	const base::flat_set<QString> &chatListNameWords() const override;
	const base::flat_set<QChar> &chatListFirstLetters() const override;
	void chatListPreloadData() override;
	void paintUserpic(
		QPainter &p,
		Ui::PeerUserpicView &view,
		const Dialogs::Ui::PaintContext &context) const override;

	void refreshChatListNameSortKey();

	void setFakeChatListMessageFrom(const MTPmessages_Messages &data);
	void checkChatListMessageRemoved(not_null<HistoryItem*> item);

	void applyChatListGroup(
		PeerId dataPeerId,
		const MTPmessages_Messages &data);

	void viewHeightAdjusted(not_null<Element*> view, int delta);
	void forgetScrollState() {
		scrollTopItem = nullptr;
		listScrollTopItemId = FullMsgId();
		listScrollTopItemDate = 0;
		listScrollTopShift = 0;
	}

	// find the correct scrollTopItem and scrollTopOffset using given top
	// of the displayed window relative to the history start coordinate
	void countScrollState(int top);

	[[nodiscard]] std::pair<Element*, int> findItemAndOffset(int top) const;

	[[nodiscard]] MsgId nextNonHistoryEntryId();

	bool folderKnown() const override;
	Data::Folder *folder() const override;
	void setFolder(
		not_null<Data::Folder*> folder,
		HistoryItem *folderDialogItem = nullptr);
	void clearFolder();

	[[nodiscard]] Data::CommunityInfo *communityListInfo() const {
		return _communityInfo;
	}
	void updateCommunityRegistration();
	void communityChatsListDateChanged(TimeId wasDate);
	[[nodiscard]] bool isLinkedCommunityMember() const;
	void setupLocalOnlyEntry();

	// Interface for Data::Histories.
	void setInboxReadTill(MsgId upTo);
	std::optional<int> countStillUnreadLocal(MsgId readTillId) const;
	void tryMarkMonoforumIntervalRead(
		MsgId wasInboxReadBefore,
		MsgId nowInboxReadBefore);
	void tryMarkForumIntervalRead(
		MsgId wasInboxReadBefore,
		MsgId nowInboxReadBefore);
	void validateMonoAndForumUnread(MsgId readTillId);

	[[nodiscard]] bool isTopPromoted() const;

	void translateOfferFrom(LanguageId id);
	[[nodiscard]] LanguageId translateOfferedFrom() const;
	void translateTo(LanguageId id);
	[[nodiscard]] LanguageId translatedTo() const;
	[[nodiscard]] bool translationOffered() const;
	void chooseTranslateTo(LanguageId id, bool translate);

	void startNewsTranslation(LanguageId to, std::vector<LanguageId> skip);
	bool offerNewsTranslation(LanguageId from);
	void finishNewsTranslation();
	[[nodiscard]] LanguageId newsTranslateTo() const;

	[[nodiscard]] HistoryTranslation *translation() const;

	void refreshHiddenLinksItems();

	const not_null<PeerData*> peer;

	// Still public data.
	std::deque<std::unique_ptr<HistoryBlock>> blocks;

	// we save the last showAtMsgId to restore the state when switching
	// between different conversation histories
	MsgId showAtMsgId = ShowAtUnreadMsgId;

	// we save a pointer of the history item at the top of the displayed window
	// together with an offset from the window top to the top of this message
	// resulting scrollTop = top(scrollTopItem) + scrollTopOffset
	Element *scrollTopItem = nullptr;
	int scrollTopOffset = 0;

	// New chat view scroll-state persistence, mirroring the list-owned
	// ListMemento::ScrollTopState, because the new ListWidget leaves the
	// blocks-based scrollTopItem above empty.
	FullMsgId listScrollTopItemId;
	TimeId listScrollTopItemDate = 0;
	int listScrollTopShift = 0;

	bool lastKeyboardInited = false;
	bool lastKeyboardUsed = false;
	MsgId lastKeyboardId = 0;
	MsgId lastKeyboardHiddenId = 0;
	PeerId lastKeyboardFrom = 0;

	mtpRequestId sendRequestId = 0;

private:
	friend class HistoryBlock;
	friend class HistoryTopMessageHint;

	enum class Flag : ushort {
		HasPendingResizedItems = (1 << 0),
		PendingAllItemsResize = (1 << 1),
		IsTopPromoted = (1 << 2),
		IsForum = (1 << 3),
		IsMonoforumAdmin = (1 << 4),
		FakeUnreadWhileOpened = (1 << 5),
		HasPinnedMessages = (1 << 6),
		ResolveChatListMessage = (1 << 7),
		MonoAndForumUnreadInvalidatePending = (1 << 8),
		HasGuestChatBotMessages = (1 << 9),
	};
	using Flags = base::flags<Flag>;
	friend inline constexpr auto is_flag_type(Flag) {
		return true;
	};

	void cacheTopPromoted(bool promoted);

	// when this item is destroyed scrollTopItem just points to the next one
	// and scrollTopOffset remains the same
	// if we are at the bottom of the window scrollTopItem == nullptr and
	// scrollTopOffset is undefined
	void getNextScrollTopItem(HistoryBlock *block, int32 i);

	// helper method for countScrollState(int top)
	[[nodiscard]] Element *findScrollTopItem(int top) const;

	[[nodiscard]] std::optional<int> countStillUnreadLocalFromMessages(
		MsgId readTillId) const;

	// this method just removes a block from the blocks list
	// when the last item from this block was detached and
	// calls the required previousItemChanged()
	void removeBlock(not_null<HistoryBlock*> block);
	void clearSharedMedia();

	not_null<HistoryItem*> insertItem(std::unique_ptr<HistoryItem> item);
	not_null<HistoryItem*> addNewItem(
		not_null<HistoryItem*> item,
		bool unread);
	not_null<HistoryItem*> addNewToBack(
		not_null<HistoryItem*> item,
		bool unread);
	void applyReplyKeyboard(not_null<HistoryItem*> item);
	void applyStreamedDraftFinish(not_null<HistoryItem*> item);

	friend class Data::SponsoredMessages;
	not_null<HistoryItem*> addNewInTheMiddle(
		not_null<HistoryItem*> item,
		int blockIndex,
		int itemIndex);

	// All this methods add a new item to the first or last block
	// depending on if we are in isBuildingFronBlock() state.
	// The last block is created on the go if it is needed.

	// Adds the item to the back or front block, depending on
	// isBuildingFrontBlock(), creating the block if necessary.
	void addItemToBlock(not_null<HistoryItem*> item);

	// Usually all new items are added to the last block.
	// Only when we scroll up and add a new slice to the
	// front we want to create a new front block.
	void startBuildingFrontBlock(int expectedItemsCount = 1);
	void finishBuildingFrontBlock();
	bool isBuildingFrontBlock() const {
		return _buildingFrontBlock != nullptr;
	}

	void addCreatedOlderSlice(
		const std::vector<not_null<HistoryItem*>> &items);

	void checkForLoadedAtTop(not_null<HistoryItem*> added);
	void mainViewRemoved(
		not_null<HistoryBlock*> block,
		not_null<Element*> view);
	void mainViewHeightAdjusted(not_null<Element*> view, int delta);

	TimeId adjustedChatListTimeId() const override;
	void changedChatListPinHook() override;

	void setOutboxReadTill(MsgId upTo);
	void readClientSideMessages();

	void applyMessageChanges(
		not_null<HistoryItem*> item,
		const MTPMessage &original);
	void applyServiceChanges(
		not_null<HistoryItem*> item,
		const MTPDmessageService &data);

	// After adding a new history slice check lastMessage / loadedAtBottom.
	void checkLastMessage();
	void setLastMessage(HistoryItem *item);
	void setLastServerMessage(HistoryItem *item);

	void refreshChatListMessage();
	void setChatListMessage(HistoryItem *item);
	std::optional<HistoryItem*> computeChatListMessageFromLast() const;
	void setChatListMessageFromLast();
	void setChatListMessageUnknown();
	void setFakeChatListMessage();
	void allowChatListMessageResolve();
	void resolveChatListMessageGroup();

	// Add all items to the unread mentions if we were not loaded at bottom and now are.
	void checkAddAllToUnreadMentions();

	void addToSharedMedia(const std::vector<not_null<HistoryItem*>> &items);
	void addToSharedMedia(
		const std::vector<not_null<HistoryItem*>> &items,
		MsgRange noSkipRange);
	void addEdgesToSharedMedia();

	void addItemsToLists(const std::vector<not_null<HistoryItem*>> &items);
	void applyLoadedReplyKeyboard(
		not_null<HistoryItem*> item,
		base::flat_set<not_null<PeerData*>> *markupSenders);
	void reinitLastKeyboard();
	bool clearUnreadOnClientSide() const;
	bool skipUnreadUpdate() const;

	HistoryItem *lastAvailableMessage() const;
	void getNextFirstUnreadMessage();
	bool nonEmptyCountMoreThan(int count) const;

	// Creates if necessary a new block for adding item.
	// Depending on isBuildingFrontBlock() gets front or back block.
	HistoryBlock *prepareBlockForAddingItem();

	void viewReplaced(not_null<const Element*> was, Element *now);

	void createLocalDraftFromCloud(
		MsgId topicRootId,
		PeerId monoforumPeerId);

	HistoryItem *insertJoinedMessage();
	void insertMessageToBlocks(not_null<HistoryItem*> item);
	void checkNewPeerMessages();
	[[nodiscard]] bool isNewPeerMessage(not_null<HistoryItem*> item) const;

	[[nodiscard]] Dialogs::BadgesState computeBadgesState() const;
	[[nodiscard]] Dialogs::BadgesState adjustBadgesStateByFolder(
		Dialogs::BadgesState state) const;
	[[nodiscard]] Dialogs::UnreadState computeUnreadState() const;
	[[nodiscard]] Dialogs::UnreadState withMyMuted(
		Dialogs::UnreadState state) const;
	void setFolderPointer(Data::Folder *folder);

	void hasUnreadMentionChanged(bool has) override;
	void hasUnreadReactionChanged(bool has) override;
	void hasUnreadPollVoteChanged(bool has) override;
	[[nodiscard]] bool useMyUnreadInParent() const;

	const std::unique_ptr<HistoryMainElementDelegateMixin> _delegateMixin;

	Flags _flags = 0;
	int _width = 0;
	int _height = 0;
	Element *_unreadBarView = nullptr;
	Element *_firstUnreadView = nullptr;
	HistoryItem *_joinedMessage = nullptr;
	HistoryItem *_newPeerNameChange = nullptr;
	HistoryItem *_newPeerPhotoChange = nullptr;
	bool _loadedAtTop = false;
	bool _loadedAtBottom = true;

	std::optional<Data::Folder*> _folder;
	Data::CommunityInfo *_communityInfo = nullptr;

	std::optional<MsgId> _inboxReadBefore;
	std::optional<MsgId> _outboxReadBefore;
	std::optional<int> _unreadCount;
	MsgId _pendingReadTill = 0;
	int _pendingReadCount = 0;
	bool _unreadCountSuppressed = false;
	int _unreadPollVotesCount = 0;
	std::optional<HistoryItem*> _lastMessage;
	std::optional<HistoryItem*> _lastServerMessage;
	base::flat_set<not_null<HistoryItem*>> _clientSideMessages;
	std::unordered_set<std::unique_ptr<HistoryItem>> _items;

	std::unique_ptr<Data::HistoryMessages> _messages;
	std::unique_ptr<HistoryStreamedDrafts> _streamedDrafts;
	std::unique_ptr<HistoryTopMessageHint> _topMessageHint;

	// This almost always is equal to _lastMessage. The only difference is
	// for a group that migrated to a supergroup. Then _lastMessage can
	// be a migrate message, but _chatListMessage should be the one before.
	std::optional<HistoryItem*> _chatListMessage;

	QString _chatListNameSortKey;

	// A pointer to the block that is currently being built.
	// We hold this pointer so we can destroy it while building
	// and then create a new one if it is necessary.
	struct BuildingBlock {
		int expectedItemsCount = 0; // optimization for block->items.reserve() call
		HistoryBlock *block = nullptr;
	};
	std::unique_ptr<BuildingBlock> _buildingFrontBlock;
	std::unique_ptr<HistoryTranslation> _translation;
	std::unique_ptr<HistoryNewsTranslation> _newsTranslation;
	LanguageId _translateToChosen;
	bool _translateTurnedOff = false;

	Data::HistoryDrafts _drafts;
	base::flat_map<Data::DraftKey, TimeId> _acceptCloudDraftsAfter;
	base::flat_map<Data::DraftKey, int> _savingCloudDraftRequests;
	base::flat_map<Data::DraftKey, Data::ForwardDraft> _forwardDrafts;
	base::flat_map<
		Data::DraftKey,
		std::unique_ptr<Data::ComposeStash>> _composeStashes;

	base::flat_map<MsgId, TimeId> _deletedMessages;

	QString _topPromotedMessage;
	QString _topPromotedType;

	HistoryView::SendActionPainter _sendActionPainter;


};

class HistoryBlock {
public:
	using Element = HistoryView::Element;

	enum class ResizeRequest {
		ReinitAll = 0,
		ResizeAll = 1,
		ResizePending = 2,
	};

	HistoryBlock(not_null<History*> history);
	HistoryBlock(const HistoryBlock &) = delete;
	HistoryBlock &operator=(const HistoryBlock &) = delete;
	~HistoryBlock();

	std::vector<std::unique_ptr<Element>> messages;

	void remove(
		not_null<Element*> view,
		Data::ViewRemovalReason reason = Data::ViewRemovalReason::Removed);
	void refreshView(not_null<Element*> view);

	int resizeGetHeight(int newWidth, ResizeRequest request);
	int y() const {
		return _y;
	}
	void setY(int y) {
		_y = y;
	}
	int height() const {
		return _height;
	}
	not_null<History*> history() const {
		return _history;
	}

	HistoryBlock *previousBlock() const {
		Expects(_indexInHistory >= 0);

		return (_indexInHistory > 0)
			? _history->blocks[_indexInHistory - 1].get()
			: nullptr;
	}
	HistoryBlock *nextBlock() const {
		Expects(_indexInHistory >= 0);

		return (_indexInHistory + 1 < _history->blocks.size())
			? _history->blocks[_indexInHistory + 1].get()
			: nullptr;
	}
	void setIndexInHistory(int index) {
		_indexInHistory = index;
	}
	int indexInHistory() const {
		Expects(_indexInHistory >= 0);
		Expects(_indexInHistory < _history->blocks.size());
		Expects(_history->blocks[_indexInHistory].get() == this);

		return _indexInHistory;
	}

protected:
	const not_null<History*> _history;

	int _y = 0;
	int _height = 0;
	int _indexInHistory = -1;

};
