/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "dialogs/dialogs_entry.h"

#include "base/options.h"
#include "base/unixtime.h"
#include "core/application.h"
#include "core/core_settings.h"
#include "data/data_changes.h"
#include "data/data_chat_filters.h"
#include "data/data_community.h"
#include "data/data_folder.h"
#include "data/data_forum.h"
#include "data/data_forum_topic.h"
#include "data/data_saved_messages.h"
#include "data/data_saved_sublist.h"
#include "data/data_session.h"
#include "dialogs/dialogs_indexed_list.h"
#include "dialogs/dialogs_key.h"
#include "dialogs/dialogs_row.h"
#include "history/history.h"
#include "history/history_item.h"
#include "main/main_session.h"
#include "main/main_session_settings.h"
#include "mainwidget.h"
#include "ui/text/format_values.h"
#include "ui/text/text_options.h"
#include "ui/ui_utility.h"

#include "styles/style_dialogs.h" // st::dialogsTextWidthMin

#include <QtGui/QColorSpace>

#include <cstring>

namespace Dialogs {
namespace {

auto DialogsPosToTopShift = 0;

uint64 DialogPosFromDate(TimeId date) {
	if (!date) {
		return 0;
	}
	return (uint64(date) << 32) | (++DialogsPosToTopShift);
}

uint64 FixedOnTopDialogPos(int index) {
	return 0xFFFFFFFFFFFF000FULL - index;
}

uint64 PinnedDialogPos(int pinnedIndex) {
	return 0xFFFFFFFF000000FFULL - pinnedIndex;
}

uint64 UnreadOnTopDialogPos(uint64 sortKeyByDate) {
	return sortKeyByDate | 0x8000000000000000ULL;
}

base::options::toggle OptionUnreadOnTop({
	.id = kOptionDialogsUnreadOnTop,
	.name = "Keep unmuted unread chats on top",
	.description = "Sort chats with new unmuted messages right below the "
		"pinned ones and keep them there until you read them.",
});

} // namespace

const char kOptionDialogsUnreadOnTop[] = "dialogs-unread-on-top";

BadgesState BadgesForUnread(
		const UnreadState &state,
		CountInBadge count,
		IncludeInBadge include) {
	const auto countMessages = (count == CountInBadge::Messages)
		|| ((count == CountInBadge::Default)
			&& Core::App().settings().countUnreadMessages());
	const auto counterFull = state.marks
		+ (countMessages ? state.messages : state.chats);
	const auto counterMuted = state.marksMuted
		+ (countMessages ? state.messagesMuted : state.chatsMuted);
	const auto unreadMuted = (counterFull <= counterMuted);

	const auto includeMuted = (include == IncludeInBadge::All)
		|| (include == IncludeInBadge::UnmutedOrAll && unreadMuted)
		|| ((include == IncludeInBadge::Default)
			&& Core::App().settings().includeMutedCounter());

	const auto marks = state.marks - (includeMuted ? 0 : state.marksMuted);
	const auto counter = counterFull - (includeMuted ? 0 : counterMuted);
	const auto mark = (counter == 1) && (marks == 1);
	return {
		.unreadCounter = mark ? 0 : counter,
		.unread = (counter > 0),
		.unreadMuted = includeMuted && (counter <= counterMuted),
		.mention = (state.mentions > 0),
		.reaction = (state.reactions > 0),
		.reactionMuted = (state.reactions <= state.reactionsMuted),
		.poll = (state.polls > 0),
		.pollMuted = (state.polls <= state.pollsMuted),
	};
}

Entry::Entry(not_null<Data::Session*> owner, Type type)
: _owner(owner)
, _flags((type == Type::History)
	? (Flag::IsThread | Flag::IsHistory)
	: (type == Type::ForumTopic)
	? (Flag::IsThread | Flag::IsForumTopic)
	: (type == Type::SavedSublist)
	? (Flag::IsThread | Flag::IsSavedSublist)
	: Flag(0)) {
}

Entry::~Entry() = default;

Data::Session &Entry::owner() const {
	return *_owner;
}

Main::Session &Entry::session() const {
	return _owner->session();
}

History *Entry::asHistory() {
	return (_flags & Flag::IsHistory)
		? static_cast<History*>(this)
		: nullptr;
}

Data::Forum *Entry::asForum() {
	return (_flags & Flag::IsHistory)
		? static_cast<History*>(this)->peer->forum()
		: nullptr;
}

Data::Folder *Entry::asFolder() {
	return (_flags & Flag::IsThread)
		? nullptr
		: static_cast<Data::Folder*>(this);
}

Data::Thread *Entry::asThread() {
	return (_flags & Flag::IsThread)
		? static_cast<Data::Thread*>(this)
		: nullptr;
}

Data::ForumTopic *Entry::asTopic() {
	return (_flags & Flag::IsForumTopic)
		? static_cast<Data::ForumTopic*>(this)
		: nullptr;
}

Data::SavedSublist *Entry::asSublist() {
	return (_flags & Flag::IsSavedSublist)
		? static_cast<Data::SavedSublist*>(this)
		: nullptr;
}

const History *Entry::asHistory() const {
	return const_cast<Entry*>(this)->asHistory();
}

const Data::Forum *Entry::asForum() const {
	return const_cast<Entry*>(this)->asForum();
}

const Data::Folder *Entry::asFolder() const {
	return const_cast<Entry*>(this)->asFolder();
}

const Data::Thread *Entry::asThread() const {
	return const_cast<Entry*>(this)->asThread();
}

const Data::ForumTopic *Entry::asTopic() const {
	return const_cast<Entry*>(this)->asTopic();
}

const Data::SavedSublist *Entry::asSublist() const {
	return const_cast<Entry*>(this)->asSublist();
}

void Entry::pinnedIndexChanged(FilterId filterId, int was, int now) {
	if (!filterId && session().supportMode()) {
		// Force reorder in support mode.
		_sortKeyInChatList = 0;
	}
	updateChatListSortPosition();
	updateChatListEntry();
	if ((was != 0) != (now != 0)) {
		changedChatListPinHook();
	}
}

void Entry::cachePinnedIndex(FilterId filterId, int index) {
	const auto i = _pinnedIndex.find(filterId);
	const auto was = (i != end(_pinnedIndex)) ? i->second : 0;
	if (index == was) {
		return;
	}
	if (!index) {
		_pinnedIndex.erase(i);
	} else if (!was) {
		_pinnedIndex.emplace(filterId, index);
	} else {
		i->second = index;
	}
	pinnedIndexChanged(filterId, was, index);
}

bool Entry::needUpdateInChatList() const {
	return inChatList() || shouldBeInChatList();
}

void Entry::updateChatListSortPosition() {
	if (session().supportMode()
		&& _sortKeyInChatList != 0
		&& session().settings().supportFixChatsOrder()) {
		updateChatListEntry();
		return;
	}
	const auto sortKeyByDate = DialogPosFromDate(adjustedChatListTimeId());
	_sortKeyByDate = (owner().dialogsUnreadOnTop()
		&& hasUnreadUnmutedForSort())
		? UnreadOnTopDialogPos(sortKeyByDate)
		: sortKeyByDate;
	const auto fixedIndex = fixedOnTopIndex();
	_sortKeyInChatList = fixedIndex
		? FixedOnTopDialogPos(fixedIndex)
		: computeSortPosition(0);
	if (needUpdateInChatList()) {
		setChatListExistence(true);
	} else {
		_sortKeyInChatList = _sortKeyByDate = 0;
	}
}

int Entry::lookupPinnedIndex(FilterId filterId) const {
	if (filterId) {
		const auto i = _pinnedIndex.find(filterId);
		return (i != end(_pinnedIndex)) ? i->second : 0;
	} else if (!_pinnedIndex.empty()) {
		return _pinnedIndex.front().first
			? 0
			: _pinnedIndex.front().second;
	}
	return 0;
}

uint64 Entry::computeSortPosition(FilterId filterId) const {
	const auto index = lookupPinnedIndex(filterId);
	return index ? PinnedDialogPos(index) : _sortKeyByDate;
}

bool Entry::hasUnreadUnmutedForSort() const {
	const auto state = chatListUnreadState();
	return (state.messages > state.messagesMuted)
		|| (state.marks > state.marksMuted)
		|| (state.reactions > state.reactionsMuted)
		|| (state.mentions > 0);
}

void Entry::updateChatListExistence() {
	if (const auto history = asHistory()) {
		if (history->peer->asMonoforum()) {
			if (!folderKnown()) {
				history->clearFolder();
			}
		}
	}
	setChatListExistence(shouldBeInChatList());
}

void Entry::notifyUnreadStateChange(const UnreadState &wasState) {
	Expects(folderKnown());
	Expects(inChatList());

	const auto nowState = chatListUnreadState();
	owner().chatsListFor(this)->unreadStateChanged(wasState, nowState);
	auto &filters = owner().chatsFilters();
	for (const auto &[filterId, links] : _chatListLinks) {
		if (filterId) {
			filters.chatsList(filterId)->unreadStateChanged(
				wasState,
				nowState);
		}
	}
	if (const auto history = asHistory()) {
		session().changes().historyUpdated(
			history,
			Data::HistoryUpdate::Flag::UnreadView);
		const auto isForFilters = [](UnreadState state) {
			return state.messages || state.marks || state.mentions;
		};
		if (isForFilters(wasState) != isForFilters(nowState)) {
			const auto wasTags = _tagColors.size();
			owner().chatsFilters().refreshHistory(history);

			// Hack for History::fakeUnreadWhileOpened().
			if (!isForFilters(nowState)
				&& (wasTags > 0)
				&& (wasTags == _tagColors.size())) {
				auto updateRequested = false;
				for (const auto &filter : filters.list()) {
					if (!(filter.flags() & Data::ChatFilter::Flag::NoRead)
						|| !_chatListLinks.contains(filter.id())
						|| filter.contains(history, true)) {
						continue;
					}
					const auto wasTagsCount = _tagColors.size();
					setColorIndexForFilterId(filter.id(), std::nullopt);
					updateRequested |= (wasTagsCount != _tagColors.size());
				}
				if (updateRequested) {
					updateChatListEntryHeight();
					session().changes().peerUpdated(
						history->peer,
						Data::PeerUpdate::Flag::Name);
				}
			}
		}
	} else if (const auto sublist = asSublist()) {
		session().changes().sublistUpdated(
			sublist,
			Data::SublistUpdate::Flag::UnreadView);
	}
	if (owner().dialogsUnreadOnTop()) {
		updateChatListSortPosition();
	}
	updateChatListEntryPostponed();
}

const Ui::Text::String &Entry::chatListNameText() const {
	const auto version = chatListNameVersion();
	if (_chatListNameVersion < version) {
		_chatListNameVersion = version;
		_chatListNameText.setText(
			st::semiboldTextStyle,
			chatListName(),
			Ui::NameTextOptions());
	}
	return _chatListNameText;
}

DateText ResolveDateText(
		DateTextCache &cache,
		TimeId date,
		crl::time now) {
	static crl::time LastNow = 0;
	static int LastTodaySerial = 0;
	if (!now || LastNow != now) {
		LastNow = now;
		LastTodaySerial = int(QDate::currentDate().toJulianDay());
	}
	if (cache.messageTimeId != date
		|| cache.todaySerial != LastTodaySerial) {
		const auto qdt = base::unixtime::parse(date);
		cache.text = Ui::FormatDialogsDate(qdt);
		cache.width = st::dialogsDateFont->width(cache.text);
		cache.messageTimeId = date;
		cache.todaySerial = LastTodaySerial;
	}
	return { cache.text, cache.width };
}

DateText Entry::chatListTimestampText(
		TimeId date,
		crl::time now) const {
	return ResolveDateText(_chatListDateCache, date, now);
}

void Entry::setChatListExistence(bool exists) {
	if (exists && _sortKeyInChatList) {
		owner().refreshChatListEntry(this);
		updateChatListEntry();
	} else {
		owner().removeChatListEntry(this);
	}
}

TimeId Entry::adjustedChatListTimeId() const {
	return chatListTimeId();
}

void Entry::changedChatListPinHook() {
}

void Entry::shareUserpicCache(not_null<const Row*> row) {
	auto &view = row->userpicView();
	const auto &image = view.cached;
	if (!view.cloud
		|| view.cloud->isNull()
		|| !view.empty.null()
		|| image.isNull()
		|| image.format() != QImage::Format_ARGB32_Premultiplied
		|| image.paintingActive()) {
		return;
	}
	const auto last = _lastUserpicRow.get();
	_lastUserpicRow = row;
	if (!last || last == row.get()) {
		return;
	}

	// Compare finished images only. The same cloud view can change in place.
	const auto &other = last->userpicView();
	const auto &cached = other.cached;
	if (other.cloud == view.cloud
		&& other.empty.null()
		&& other.shape == view.shape
		&& other.paletteVersion == view.paletteVersion
		&& cached.size() == image.size()
		&& cached.format() == image.format()
		&& !cached.paintingActive()
		&& cached.bytesPerLine() == image.bytesPerLine()
		&& cached.devicePixelRatio() == image.devicePixelRatio()
		&& cached.colorSpace() == image.colorSpace()
		&& cached.dotsPerMeterX() == image.dotsPerMeterX()
		&& cached.dotsPerMeterY() == image.dotsPerMeterY()
		&& cached.offset() == image.offset()
		&& cached.textKeys().isEmpty()
		&& image.textKeys().isEmpty()
		&& !std::memcmp(cached.constBits(), image.constBits(), image.sizeInBytes())) {
		view.cached = cached;
	}
}

RowsByLetter *Entry::chatListLinks(FilterId filterId) {
	const auto i = _chatListLinks.find(filterId);
	return (i != end(_chatListLinks)) ? &i->second : nullptr;
}

const RowsByLetter *Entry::chatListLinks(FilterId filterId) const {
	const auto i = _chatListLinks.find(filterId);
	return (i != end(_chatListLinks)) ? &i->second : nullptr;
}

Row *Entry::maybeMainChatListLink(FilterId filterId) const {
	const auto links = chatListLinks(filterId);
	return links ? links->main.get() : nullptr;
}

PositionChange Entry::adjustByPosInChatList(
		FilterId filterId,
		not_null<MainList*> list) {
	const auto links = chatListLinks(filterId);
	Assert(links != nullptr);
	const auto from = links->main->top();
	list->indexed()->adjustByDate(*links);
	const auto to = links->main->top();
	return { .from = from, .to = to, .height = links->main->height() };
}

void Entry::setChatListTimeId(TimeId date) {
	const auto was = std::exchange(_timeId, date);
	updateChatListSortPosition();
	if (const auto folder = this->folder()) {
		folder->updateChatListSortPosition();
	}
	if (was != date) {
		if (const auto history = asHistory()) {
			history->communityChatsListDateChanged(was);
		}
	}
}

void Entry::setColorIndexForFilterId(
		FilterId filterId,
		std::optional<uint8> colorIndex) {
	if (!filterId) {
		return;
	}
	if (colorIndex) {
		_tagColors[filterId] = *colorIndex;
	} else {
		_tagColors.remove(filterId);
	}
}

not_null<Row*> Entry::addToChatList(
		FilterId filterId,
		not_null<MainList*> list) {
	if (filterId) {
		const auto &list = owner().chatsFilters().list();
		const auto it = ranges::find(list, filterId, &Data::ChatFilter::id);
		if (it != end(list)) {
			setColorIndexForFilterId(filterId, it->colorIndex());
		}
	}
	if (const auto main = maybeMainChatListLink(filterId)) {
		return main;
	}
	return _chatListLinks.emplace(
		filterId,
		list->addEntry(this)
	).first->second.main;
}

void Entry::removeFromChatList(
		FilterId filterId,
		not_null<MainList*> list) {
	if (isPinnedDialog(filterId)) {
		list->pinned()->setPinned(this, false);
		owner().notifyPinnedDialogsOrderUpdated();
	}
	if (filterId) {
		const auto it = _tagColors.find(filterId);
		if (it != end(_tagColors)) {
			_tagColors.erase(it);
		}
	}

	const auto i = _chatListLinks.find(filterId);
	if (i == end(_chatListLinks)) {
		return;
	}
	_chatListLinks.erase(i);
	list->removeEntry(this);
}

void Entry::removeChatListEntryByLetter(FilterId filterId, QChar letter) {
	const auto i = _chatListLinks.find(filterId);
	if (i != end(_chatListLinks)) {
		i->second.letters.remove(letter);
	}
}

void Entry::addChatListEntryByLetter(
		FilterId filterId,
		QChar letter,
		not_null<Row*> row) {
	const auto i = _chatListLinks.find(filterId);
	if (i != end(_chatListLinks)) {
		i->second.letters.emplace(letter, row);
	}
}

void Entry::refreshListVisibility() {
	for (const auto &[id, links] : _chatListLinks) {
		const auto list = id
			? owner().chatsFilters().chatsList(id)
			: owner().chatsListFor(this);
		list->refreshVisibility(links.main);
	}
	const auto history = asHistory();
	if (history && history->isLinkedCommunityMember()) {
		history->communityListInfo()->oneUnreadStateChanged();
	}
}

void Entry::setPendingClear(bool pending) {
	if (pending != pendingClear()) {
		if (pending) {
			_flags |= Flag::PendingClear;
		} else {
			_flags &= ~Flag::PendingClear;
		}
		refreshListVisibility();
	}
	updateChatListEntry();
}

bool Entry::pendingClear() const {
	return (_flags & Flag::PendingClear);
}

void Entry::setPendingRemoval(bool pending) {
	if (pending == pendingRemoval()) {
		return;
	}
	if (pending) {
		_flags |= Flag::PendingRemoval;
	} else {
		_flags &= ~Flag::PendingRemoval;
	}
	refreshListVisibility();
	if (const auto topic = asTopic()) {
		topic->forum()->topicVisibilityChanged();
	} else if (const auto sublist = asSublist()) {
		sublist->parent()->sublistVisibilityChanged();
	} else if (const auto archive = folder()) {
		archive->reorderLastHistories();
	}
	session().changes().entryUpdated(
		this,
		Data::EntryUpdate::Flag::Visibility);
}

bool Entry::pendingRemoval() const {
	return (_flags & Flag::PendingRemoval);
}

void Entry::updateChatListEntry() {
	_flags &= ~Flag::UpdatePostponed;
	session().changes().entryUpdated(this, Data::EntryUpdate::Flag::Repaint);
}

void Entry::updateChatListEntryPostponed() {
	if (_flags & Flag::UpdatePostponed) {
		return;
	}
	_flags |= Flag::UpdatePostponed;
	Ui::PostponeCall(this, [=] {
		if (_flags & Flag::UpdatePostponed) {
			updateChatListEntry();
		}
	});
}

void Entry::updateChatListEntryHeight() {
	session().changes().entryUpdated(this, Data::EntryUpdate::Flag::Height);
}

bool Entry::hasChatsFilterTags(FilterId exclude) const {
	if (!owner().chatsFilters().tagsEnabled()) {
		return false;
	}
	if (exclude) {
		if (_tagColors.size() == 1) {
			if (_tagColors.begin()->first == exclude) {
				return false;
			}
		}
	}
	return !_tagColors.empty();
}

} // namespace Dialogs
