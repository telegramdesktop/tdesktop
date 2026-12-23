/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "api/api_news_feed.h"

#include "api/api_news_settings.h"
#include "apiwrap.h"
#include "core/application.h"
#include "data/components/sponsored_messages.h"
#include "data/data_channel.h"
#include "data/data_histories.h"
#include "data/data_peer_values.h"
#include "data/data_session.h"
#include "dialogs/dialogs_news_section.h"
#include "history/history.h"
#include "history/history_item.h"
#include "main/main_app_config.h"
#include "main/main_session.h"
#include "window/window_separate_id.h"
#include "window/window_session_controller.h"

namespace Api {
namespace {

constexpr auto kAddedFeedFilterId = 0;
constexpr auto kNewPostsDelay = int64(600);
constexpr auto kReadRetryDelay = crl::time(5000);
constexpr auto kReadRetryDelayMax = crl::time(600'000);
constexpr auto kRefreshPeersPerRequest = 100;
constexpr auto kVisitBackgroundTimeout = 5 * 60 * crl::time(1000);

[[nodiscard]] Data::MessagePosition PositionFromMTP(
		const MTPFeedPosition &position) {
	const auto &data = position.data();
	return {
		.fullId = FullMsgId(peerFromMTP(data.vpeer()), data.vid().v),
		.date = data.vdate().v,
	};
}

[[nodiscard]] MTPFeedPosition PositionToMTP(
		const Data::MessagePosition &position) {
	return MTP_feedPosition(
		MTP_int(position.date),
		peerToMTP(position.fullId.peer),
		MTP_int(position.fullId.msg));
}

[[nodiscard]] Data::MessagePosition PositionFromMessage(
		const MTPMessage &message) {
	const auto peer = PeerFromMessage(message);
	const auto id = IdFromMessage(message);
	const auto date = DateFromMessage(message);
	if (!peer || !IsServerMsgId(id) || date <= 0) {
		return {};
	}
	return { .fullId = FullMsgId(peer, id), .date = date };
}

[[nodiscard]] Data::MessagePosition NextOffset(
		const MTPDfeed_feedMessages &data,
		Data::MessagePosition oldest) {
	if (const auto min = data.vmin_position()) {
		const auto position = PositionFromMTP(*min);
		if (position && (!oldest || position <= oldest)) {
			return position;
		}
	}
	return oldest;
}

[[nodiscard]] bool IsAddedReadFeed(const MTPUpdate &update) {
	return (update.type() == mtpc_updateReadFeed)
		&& (update.c_updateReadFeed().vfilter_id().v == kAddedFeedFilterId);
}

[[nodiscard]] bool CarriesAddedReadFeed(const MTPUpdates &updates) {
	return updates.match([](const MTPDupdates &data) {
		return ranges::any_of(data.vupdates().v, IsAddedReadFeed);
	}, [](const MTPDupdatesCombined &data) {
		return ranges::any_of(data.vupdates().v, IsAddedReadFeed);
	}, [](const MTPDupdateShort &data) {
		return IsAddedReadFeed(data.vupdate());
	}, [](const auto &) {
		return false;
	});
}

[[nodiscard]] Data::MessagePosition ReadMarkFromFeed(
		const MTPfeed_FeedMessages &result) {
	return result.match([](const MTPDfeed_feedMessages &data) {
		const auto read = data.vread_max_position();
		return read ? PositionFromMTP(*read) : Data::MessagePosition();
	}, [](const MTPDfeed_feedMessagesNotModified &) {
		return Data::MessagePosition();
	});
}

[[nodiscard]] bool KnownDeleted(
		not_null<Data::Session*> owner,
		PeerId peerId,
		MsgId id) {
	const auto channel = owner->channelLoaded(peerToChannel(peerId));
	if (channel && id <= channel->availableMinId()) {
		return true;
	}
	const auto history = owner->historyLoaded(peerId);
	return history && history->isMessageDeleted(id);
}

[[nodiscard]] bool KnownDeleted(
		not_null<Data::Session*> owner,
		const MTPMessage &message) {
	return KnownDeleted(
		owner,
		PeerFromMessage(message),
		IdFromMessage(message));
}

[[nodiscard]] HistoryItemsList AddExistingPosts(
		not_null<Main::Session*> session,
		const MTPDfeed_feedMessages &data) {
	const auto owner = &session->data();
	owner->processUsers(data.vusers());
	owner->processChats(data.vchats());

	const auto &messages = data.vmessages().v;
	auto result = HistoryItemsList();
	result.reserve(messages.size());
	for (const auto &message : messages) {
		if (KnownDeleted(owner, message)) {
			continue;
		} else if (const auto item = owner->addNewMessage(
				message,
				MessageFlags(),
				NewMessageType::Existing)) {
			result.push_back(item);
		}
	}
	return result;
}

[[nodiscard]] History *TrackedHistory(
		not_null<Main::Session*> session,
		PeerId peerId) {
	const auto history = session->data().historyLoaded(peerId);
	if (!history || !history->trackUnreadMessages()) {
		return nullptr;
	}
	const auto channel = history->peer->asChannel();
	return (channel && channel->isCommunity()) ? nullptr : history;
}

[[nodiscard]] HistoryItemsList AppliedMessages(
		not_null<Data::Session*> owner,
		const MTPVector<MTPMessage> &messages) {
	auto result = HistoryItemsList();
	result.reserve(messages.v.size());
	for (const auto &message : messages.v) {
		if (const auto item = owner->message(
				PeerFromMessage(message),
				IdFromMessage(message))) {
			result.push_back(item);
		}
	}
	return result;
}

[[nodiscard]] base::flat_map<PeerId, MsgId> AcceptedReadFrontiers(
		not_null<Data::Session*> owner,
		const MTPDmessages_peerDialogs &data) {
	auto result = base::flat_map<PeerId, MsgId>();
	for (const auto &dialog : data.vdialogs().v) {
		dialog.match([&](const MTPDdialog &fields) {
			const auto peerId = peerFromMTP(fields.vpeer());
			const auto reported = MsgId(fields.vread_inbox_max_id().v);
			const auto history = owner->historyLoaded(peerId);
			if (!history || history->inboxReadTillId() <= reported) {
				result.emplace(peerId, reported);
			}
		}, [](const auto &) {});
	}
	return result;
}

[[nodiscard]] base::flat_set<PeerId> StaleUnreadCounts(
		not_null<Data::Session*> owner,
		const base::flat_map<PeerId, MsgId> &accepted) {
	auto result = base::flat_set<PeerId>();
	for (const auto &[peerId, reported] : accepted) {
		const auto history = owner->historyLoaded(peerId);
		if (history && history->inboxReadTillId() > reported) {
			result.emplace(peerId);
		}
	}
	return result;
}

[[nodiscard]] bool OlderThanApplied(
		not_null<History*> history,
		const MTPDdialog &dialog) {
	const auto channel = history->peer->asChannel();
	const auto pts = dialog.vpts();
	return channel
		&& pts
		&& channel->ptsInited()
		&& (channel->pts() > pts->v);
}

[[nodiscard]] bool CarriesNewerUnread(
		not_null<History*> history,
		const MTPDdialog &dialog) {
	const auto reported = MsgId(dialog.vread_inbox_max_id().v);
	const auto local = history->inboxReadTillId();
	return (reported > local)
		|| ((reported == local)
			&& (!history->unreadCountKnown()
				|| (history->unreadCount() != dialog.vunread_count().v)
				|| (history->unreadMark() != dialog.is_unread_mark())));
}

[[nodiscard]] Data::Folder *CurrentFolder(
		not_null<History*> history,
		const MTPDdialog &dialog) {
	if (history->folderKnown()) {
		return history->folder();
	}
	const auto id = dialog.vfolder_id().value_or_empty();
	return id ? history->owner().folder(id).get() : nullptr;
}

} // namespace

bool NewsAvailable(not_null<Main::Session*> session) {
	const auto value = session->appConfig().get<QString>(
		u"news_feed"_q,
		u"enabled"_q);
	return (value == u"premium"_q)
		? session->premium()
		: (value != u"disabled"_q);
}

rpl::producer<bool> NewsAvailableValue(not_null<Main::Session*> session) {
	const auto weak = base::make_weak(session);
	return rpl::merge(
		session->appConfig().value(),
		Data::AmPremiumValue(session) | rpl::to_empty
	) | rpl::take_while([=] {
		return weak != nullptr;
	}) | rpl::map([=] {
		return NewsAvailable(session);
	}) | rpl::distinct_until_changed();
}

bool UsesNewsSubscription(not_null<PeerData*> peer) {
	return peer->isBroadcast() && NewsAvailable(&peer->session());
}

bool CloseNewsOnError(
		not_null<Main::Session*> session,
		const MTP::Error &error) {
	const auto &type = error.type();
	if (type != u"ACCESS_DENIED"_q
		&& type != u"PREMIUM_ACCOUNT_REQUIRED"_q) {
		return false;
	}
	if (const auto section = Dialogs::FindNewsSection(session)) {
		crl::on_main(section, [=] {
			const auto controller = section->controller();
			if (controller->windowId().type == Window::SeparateType::News) {
				Core::App().closeWindow(&controller->window());
			} else {
				controller->closeNews();
			}
		});
	}
	return true;
}

bool NewsFeedBefore(
		const Data::MessagePosition &a,
		const Data::MessagePosition &b) {
	if (a.date != b.date) {
		return (a.date < b.date);
	} else if (a.fullId.peer != b.fullId.peer) {
		// The server ranks the smaller peer as newer within one second.
		return (a.fullId.peer.value > b.fullId.peer.value);
	}
	return (a.fullId.msg < b.fullId.msg);
}

NewsFeed::NewsFeed(
	not_null<Main::Session*> session,
	NewsFeedType type,
	const QString &query)
: _session(session)
, _type(type)
, _query(query)
, _api(&session->mtp()) {
	Expects(query.isEmpty() || type == NewsFeedType::ForYou);
}

void NewsFeed::requestNext(int limit, bool refresh) {
	if (_requestId || (_full && !refresh)) {
		return;
	} else if (_type == NewsFeedType::ForYou) {
		requestForYou(limit, refresh);
		return;
	}
	using Flag = MTPfeed_getFeed::Flag;
	const auto revision = _session->api().newsSettings().nextSourcesRevision();
	_requestId = _api.request(MTPfeed_GetFeed(
		MTP_flags(_offset ? Flag::f_offset_position : Flag()),
		MTP_int(kAddedFeedFilterId),
		MTPFeedSourcesSettings(), // settings
		_offset ? PositionToMTP(_offset) : MTPFeedPosition(),
		MTP_int(0),
		MTP_int(limit),
		MTPFeedPosition(),
		MTPFeedPosition(),
		MTP_long(0)
	)).done([=](const MTPfeed_FeedMessages &result) {
		_requestId = 0;
		_session->api().newsSettings().applyFeed(result, revision);
		if (result.type() == mtpc_feed_feedMessages) {
			applyPage(result.c_feed_feedMessages());
		} else if (!_offset) {
			_pages.fire(NewsFeedPage());
		}
	}).fail([=](const MTP::Error &error) {
		_requestId = 0;
		CloseNewsOnError(_session, error);
	}).send();
}

void NewsFeed::requestForYou(int limit, bool refresh) {
	if (_query.isEmpty() && (refresh || _delivered.empty())) {
		_requestedAt = QDateTime::currentSecsSinceEpoch();
	}
	using Flag = MTPfeed_getForYou::Flag;
	_requestId = _api.request(MTPfeed_GetForYou(
		MTP_flags((_query.isEmpty() ? Flag() : Flag::f_query)
			| (refresh ? Flag::f_refresh : Flag())),
		MTP_string(_query),
		MTP_int(limit)
	)).done([=](const MTPfeed_ForYouFeed &result) {
		applyForYou(result.data(), refresh);
	}).fail([=](const MTP::Error &error) {
		_requestId = 0;
		if (!CloseNewsOnError(_session, error) && refresh) {
			_pages.fire(NewsFeedPage{ .refresh = true });
		}
	}).send();
}

void NewsFeed::resumeAfterPrepend() {
	_full = false;
}

void NewsFeed::requestAds(Fn<void(Data::SponsoredForNews&&)> done) {
	if (_adsRequestId || !_query.isEmpty()) {
		return;
	}
	using Flag = MTPfeed_getSponsoredMessages::Flag;
	_adsRequestId = _api.request(MTPfeed_GetSponsoredMessages(
		MTP_flags((_type == NewsFeedType::ForYou) ? Flag::f_for_you : Flag())
	)).done([=](const MTPmessages_SponsoredMessages &result) {
		auto batch = _session->sponsoredMessages().parseForNews(result);
		_adsRequestId = 0;
		done(std::move(batch));
	}).fail([=](const MTP::Error &error) {
		_adsRequestId = 0;
		CloseNewsOnError(_session, error);
		done(Data::SponsoredForNews());
	}).handleAllErrors().send();
}

bool NewsFeed::newDue() const {
	const auto now = QDateTime::currentSecsSinceEpoch();
	return !_requestId
		&& (now < _requestedAt || now - _requestedAt >= kNewPostsDelay);
}

bool NewsFeed::loading() const {
	return _requestId != 0;
}

bool NewsFeed::adsLoading() const {
	return _adsRequestId != 0;
}

bool NewsFeed::full() const {
	return _full;
}

rpl::producer<NewsFeedPage> NewsFeed::pages() const {
	return _pages.events();
}

void NewsFeed::applyPage(const MTPDfeed_feedMessages &data) {
	const auto owner = &_session->data();
	owner->processUsers(data.vusers());
	owner->processChats(data.vchats());

	const auto &messages = data.vmessages().v;
	auto page = NewsFeedPage{ .units = int(messages.size()) };
	auto oldest = Data::MessagePosition();
	page.ids.reserve(messages.size());
	for (const auto &message : messages) {
		const auto position = PositionFromMessage(message);
		if (position && (!oldest || position < oldest)) {
			oldest = position;
		}
		if (const auto item = owner->addNewMessage(
				message,
				MessageFlags(),
				NewMessageType::Existing)) {
			page.ids.push_back(item->fullId());
		}
	}
	if (messages.isEmpty()) {
		_full = true;
	} else if (const auto next = NextOffset(data, oldest)) {
		if (!_offset || next < _offset) {
			_offset = next;
			page.advanced = true;
		}
	}
	if (const auto read = data.vread_max_position()) {
		_session->api().newsReadMark().applyServerMark(*read);
	}
	_pages.fire(std::move(page));
}

void NewsFeed::applyForYou(const MTPDfeed_forYouFeed &data, bool refresh) {
	const auto owner = &_session->data();
	owner->processUsers(data.vusers());
	owner->processChats(data.vchats());

	const auto &items = data.vitems().v;
	auto page = NewsFeedPage{
		.units = int(items.size()),
		.refresh = refresh,
	};
	auto loaded = HistoryItemsList();
	page.ids.reserve(items.size());
	page.ranks.reserve(items.size());
	auto rank = 0;
	if (const auto id = data.vrecommendation_id()) {
		page.recommendationId = id->v;
	}
	const auto deliver = [&](const MTPMessage &message) {
		const auto id = FullMsgId(
			PeerFromMessage(message),
			IdFromMessage(message));
		if (_delivered.contains(id)
			|| KnownDeleted(owner, id.peer, id.msg)) {
			return;
		}
		const auto item = owner->addNewMessage(
			message,
			MessageFlags(),
			NewMessageType::Existing);
		if (!item) {
			return;
		}
		loaded.push_back(item);
		if (_delivered.emplace(item->fullId()).second) {
			page.ids.push_back(item->fullId());
			page.ranks.push_back(rank);
		}
	};
	for (const auto &feedItem : items) {
		feedItem.match([&](const MTPDfeedItemMessage &fields) {
			++rank;
			deliver(fields.vmessage());
		}, [&](const MTPDfeedItemMessageGroup &fields) {
			++rank;
			for (const auto &message : fields.vmessages().v) {
				deliver(message);
			}
		}, [&](const MTPDfeedItemInterestCategories &) {
			if (page.interests < 0) {
				page.interests = int(page.ids.size());
			}
		});
	}
	// A search portion without a new post ends that search.
	if (!refresh
		&& (items.isEmpty() || (!_query.isEmpty() && page.ids.empty()))) {
		_full = true;
	}
	_session->api().newsReadMark().notifyExistingPostsLoaded(
		std::move(loaded));
	page.advanced = !page.ids.empty();
	_requestId = 0;
	_pages.fire(std::move(page));
}

NewsReadMark::NewsReadMark(not_null<ApiWrap*> api)
: _session(&api->session())
, _api(&api->instance())
, _retryTimer([=] { send(); }) {
}

Data::MessagePosition NewsReadMark::issuedTill() const {
	return NewsFeedBefore(_mark, _sent.till) ? _sent.till : _mark;
}

Data::MessagePosition NewsReadMark::readTill() const {
	const auto issued = issuedTill();
	return NewsFeedBefore(issued, _pending.till) ? _pending.till : issued;
}

rpl::producer<Data::MessagePosition> NewsReadMark::readTillChanges() const {
	return _readTillChanges.events();
}

rpl::producer<HistoryItemsList> NewsReadMark::existingPostsLoaded() const {
	return _existingPostsLoaded.events();
}

void NewsReadMark::notifyExistingPostsLoaded(HistoryItemsList items) {
	if (!items.empty()) {
		_existingPostsLoaded.fire(std::move(items));
	}
}

void NewsReadMark::applyServerMark(const MTPFeedPosition &position) {
	applyMark(PositionFromMTP(position));
}

void NewsReadMark::apply(const MTPDupdateReadFeed &data) {
	if (data.vfilter_id().v == kAddedFeedFilterId) {
		applyMark(PositionFromMTP(data.vmax_position()));
	}
}

void NewsReadMark::read(
		Data::MessagePosition till,
		const base::flat_set<PeerId> &channels) {
	if (!till.fullId.peer
		|| !IsServerMsgId(till.fullId.msg)
		|| till.date <= 0
		|| !NewsFeedBefore(issuedTill(), till)) {
		dropPending();
		return;
	}
	const auto was = readTill();
	_pending = Read{ .till = till, .channels = channels };
	send();
	if (NewsFeedBefore(was, till)) {
		_readTillChanges.fire_copy(till);
	}
}

void NewsReadMark::dropPending() {
	_pending = Read();
	_retryTimer.cancel();
	_retryDelay = 0;
}

void NewsReadMark::revokePending() {
	_pending = Read();
}

void NewsReadMark::applyMark(Data::MessagePosition mark) {
	if (!mark || !NewsFeedBefore(_mark, mark)) {
		return;
	}
	const auto was = readTill();
	_mark = mark;
	if (_pending.till && !NewsFeedBefore(_mark, _pending.till)) {
		dropPending();
	}
	const auto now = readTill();
	if (NewsFeedBefore(was, now)) {
		_readTillChanges.fire_copy(now);
	}
}

void NewsReadMark::send() {
	if (_requestId) {
		return;
	} else if (!NewsFeedBefore(_mark, _pending.till)) {
		dropPending();
		return;
	} else if (_retryTimer.isActive() || _refreshesLeft > 0) {
		return;
	}
	_sent = base::take(_pending);
	_requestId = _api.request(MTPfeed_ReadFeed(
		MTP_int(kAddedFeedFilterId),
		PositionToMTP(_sent.till)
	)).done([=](const MTPUpdates &result) {
		sendDone(result);
	}).fail([=](const MTP::Error &error) {
		sendFail();
		CloseNewsOnError(_session, error);
	}).send();
}

void NewsReadMark::sendDone(const MTPUpdates &result) {
	const auto done = base::take(_sent);
	_session->api().applyUpdates(result);
	requestRefresh(done.channels);
	if (CarriesAddedReadFeed(result)) {
		finishSent(done.till);
	} else {
		requestConfirmation(done.till);
	}
}

void NewsReadMark::requestConfirmation(Data::MessagePosition till) {
	const auto revision = _session->api().newsSettings().nextSourcesRevision();
	_requestId = _api.request(MTPfeed_GetFeed(
		MTP_flags(0),
		MTP_int(kAddedFeedFilterId),
		MTPFeedSourcesSettings(), // settings
		MTPFeedPosition(),
		MTP_int(0),
		MTP_int(1),
		MTPFeedPosition(),
		MTPFeedPosition(),
		MTP_long(0)
	)).done([=](const MTPfeed_FeedMessages &result) {
		_session->api().newsSettings().applyFeed(result, revision);
		if (result.type() == mtpc_feed_feedMessages) {
			notifyExistingPostsLoaded(
				AddExistingPosts(_session, result.c_feed_feedMessages()));
		}
		if (const auto mark = ReadMarkFromFeed(result)) {
			applyMark(mark);
			finishSent(till);
		} else {
			sendFail();
		}
	}).fail([=](const MTP::Error &error) {
		sendFail();
		CloseNewsOnError(_session, error);
	}).send();
}

void NewsReadMark::finishSent(Data::MessagePosition till) {
	if (NewsFeedBefore(_mark, till)) {
		sendFail();
		return;
	}
	_retryDelay = 0;
	_requestId = 0;
	send();
}

void NewsReadMark::sendFail() {
	_requestId = 0;
	_sent = Read();
	_pending = Read();
	_retryDelay = _retryDelay
		? std::min(_retryDelay * 2, kReadRetryDelayMax)
		: kReadRetryDelay;
	_retryTimer.callOnce(_retryDelay);
	_readTillChanges.fire_copy(readTill());
}

NewsReadMark::Unread NewsReadMark::CurrentUnread(
		not_null<History*> history) {
	return {
		.inboxTill = history->inboxReadTillId(),
		.count = (history->unreadCountKnown()
			? std::make_optional(history->unreadCount())
			: std::nullopt),
		.mark = history->unreadMark(),
	};
}

void NewsReadMark::requestRefresh(const base::flat_set<PeerId> &channels) {
	auto histories = std::vector<not_null<History*>>();
	for (const auto peerId : channels) {
		if (const auto history = TrackedHistory(_session, peerId)) {
			histories.push_back(history);
		}
	}
	const auto count = int(histories.size());
	for (auto from = 0; from < count; from += kRefreshPeersPerRequest) {
		const auto till = std::min(from + kRefreshPeersPerRequest, count);
		auto peers = QVector<MTPInputDialogPeer>();
		auto sent = SentUnread();
		peers.reserve(till - from);
		sent.reserve(till - from);
		for (auto i = from; i != till; ++i) {
			const auto history = histories[i];
			peers.push_back(MTP_inputDialogPeer(history->peer->input()));
			sent.emplace(history->peer->id, CurrentUnread(history));
		}
		++_refreshesLeft;
		_api.request(MTPmessages_GetPeerDialogs(
			MTP_vector(std::move(peers))
		)).done([=, sent = std::move(sent)](
				const MTPmessages_PeerDialogs &result) {
			refreshDone(sent, result);
		}).fail([=] {
			finishRefresh();
		}).send();
	}
}

void NewsReadMark::refreshDone(
		const SentUnread &sent,
		const MTPmessages_PeerDialogs &result) {
	const auto owner = &_session->data();
	auto &histories = owner->histories();
	const auto &data = result.data();
	auto freshDialogs = QVector<MTPDialog>();
	auto freshPeers = base::flat_set<PeerId>();
	auto partial = std::vector<not_null<const MTPDdialog*>>();
	auto corrections = base::flat_set<PeerId>();
	for (const auto &dialog : data.vdialogs().v) {
		if (dialog.type() != mtpc_dialog) {
			continue;
		}
		const auto &fields = dialog.c_dialog();
		const auto peerId = peerFromMTP(fields.vpeer());
		const auto i = sent.find(peerId);
		const auto history = owner->historyLoaded(peerId);
		const auto top = MsgId(fields.vtop_message().v);
		if (i == end(sent)
			|| !history
			|| histories.dialogEntryQueued(history)) {
			continue;
		} else if (OlderThanApplied(history, fields)
			|| (CurrentUnread(history) != i->second)) {
			if (CarriesNewerUnread(history, fields)) {
				corrections.emplace(peerId);
			}
		} else if (top && KnownDeleted(owner, peerId, top)) {
			partial.push_back(&fields);
		} else {
			freshDialogs.push_back(dialog);
			freshPeers.emplace(peerId);
		}
	}
	auto surviving = QVector<MTPMessage>();
	auto freshMessages = QVector<MTPMessage>();
	auto existing = QVector<MTPMessage>();
	for (const auto &message : data.vmessages().v) {
		if (KnownDeleted(owner, message)) {
			continue;
		}
		surviving.push_back(message);
		if (freshPeers.contains(PeerFromMessage(message))) {
			freshMessages.push_back(message);
		} else {
			existing.push_back(message);
		}
	}
	const auto fresh = MTP_messages_peerDialogs(
		data.vflags(),
		MTP_vector<MTPForumTopic>(data.vtopics().value_or_empty()),
		MTP_vector<MTPDialog>(std::move(freshDialogs)),
		MTP_vector<MTPMessage>(std::move(freshMessages)),
		data.vchats(),
		data.vusers(),
		data.vstate());
	const auto accepted = AcceptedReadFrontiers(owner, fresh.data());
	histories.applyPeerDialogs(fresh);
	for (const auto &fields : partial) {
		const auto history = owner->history(peerFromMTP(fields->vpeer()));
		history->applyDialogFields(
			CurrentFolder(history, *fields),
			fields->vunread_count().v,
			fields->vread_inbox_max_id().v,
			fields->vread_outbox_max_id().v);
		history->setUnreadMark(fields->is_unread_mark());
	}
	owner->processMessages(existing, NewMessageType::Existing);
	notifyExistingPostsLoaded(AppliedMessages(
		owner,
		MTP_vector<MTPMessage>(std::move(surviving))));
	for (const auto peerId : StaleUnreadCounts(owner, accepted)) {
		corrections.emplace(peerId);
	}
	requestRefresh(corrections);
	finishRefresh();
}

void NewsReadMark::finishRefresh() {
	if (!--_refreshesLeft && _pending.till) {
		send();
	}
}

NewsVisit::NewsVisit() {
	Core::App().appDeactivatedValue(
	) | rpl::distinct_until_changed(
	) | rpl::on_next([=](bool deactivated) {
		if (deactivated) {
			_backgroundSince = crl::now();
			return;
		}
		const auto since = base::take(_backgroundSince);
		if (_visit && since && crl::now() - since > kVisitBackgroundTimeout) {
			_visit = std::nullopt;
			_changes.fire({});
		}
	}, _lifetime);
}

void NewsVisit::start(
		PeerId channel,
		uint64 recommendationId,
		int rank,
		base::flat_map<FullMsgId, int> opened) {
	_visit = Visit{
		.channel = channel,
		.recommendationId = recommendationId,
		.rank = rank,
		.opened = std::move(opened),
	};
	_changes.fire({});
}

void NewsVisit::channelEntered(not_null<PeerData*> peer) {
	if (_visit && peer->isBroadcast()) {
		_visit = std::nullopt;
		_changes.fire({});
	}
}

std::optional<Recommendation> NewsVisit::lookup(FullMsgId id) const {
	if (!_visit || _visit->channel != id.peer) {
		return std::nullopt;
	}
	const auto i = _visit->opened.find(id);
	if (i != end(_visit->opened)) {
		return Recommendation{
			.id = _visit->recommendationId,
			.rank = i->second,
			.role = RecommendationRole::Opened,
		};
	}
	return Recommendation{
		.id = _visit->recommendationId,
		.rank = _visit->rank,
		.role = RecommendationRole::Neighbour,
	};
}

rpl::producer<> NewsVisit::changes() const {
	return _changes.events();
}

} // namespace Api
