/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "api/api_news_feed.h"

#include "apiwrap.h"
#include "data/data_histories.h"
#include "data/data_session.h"
#include "history/history.h"
#include "history/history_item.h"
#include "main/main_session.h"

namespace Api {
namespace {

constexpr auto kAddedFeedFilterId = 0;
constexpr auto kPerPage = 30;
constexpr auto kReadRetryDelay = crl::time(5000);
constexpr auto kReadRetryDelayMax = crl::time(600'000);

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

[[nodiscard]] History *TrackedHistory(
		not_null<Main::Session*> session,
		PeerId peerId) {
	const auto history = session->data().historyLoaded(peerId);
	return (history && history->trackUnreadMessages()) ? history : nullptr;
}

void RefreshReadChannels(
		not_null<Main::Session*> session,
		const base::flat_set<PeerId> &channels) {
	auto &histories = session->data().histories();
	for (const auto peerId : channels) {
		const auto history = TrackedHistory(session, peerId);
		if (!history) {
			continue;
		}
		histories.requestDialogEntry(history, [=] {
			// WHY: a joined request may predate the read, so ask once more,
			// queued, as dialogEntryApplied() drops requests in its own stack.
			crl::on_main(session, [=] {
				if (const auto again = TrackedHistory(session, peerId)) {
					session->data().histories().requestDialogEntry(again);
				}
			});
		});
	}
}

} // namespace

NewsFeed::NewsFeed(not_null<Main::Session*> session, NewsFeedType type)
: _session(session)
, _type(type)
, _api(&session->mtp()) {
}

void NewsFeed::requestNext() {
	if (_requestId || _full) {
		return;
	} else if (_type == NewsFeedType::ForYou) {
		requestForYou();
		return;
	}
	using Flag = MTPfeed_getFeed::Flag;
	_requestId = _api.request(MTPfeed_GetFeed(
		MTP_flags(_offset ? Flag::f_offset_position : Flag()),
		MTP_int(kAddedFeedFilterId),
		_offset ? PositionToMTP(_offset) : MTPFeedPosition(),
		MTP_int(0),
		MTP_int(kPerPage),
		MTPFeedPosition(),
		MTPFeedPosition(),
		MTP_long(0)
	)).done([=](const MTPfeed_FeedMessages &result) {
		_requestId = 0;
		if (result.type() == mtpc_feed_feedMessages) {
			applyPage(result.c_feed_feedMessages());
		}
	}).fail([=] {
		_requestId = 0;
	}).send();
}

void NewsFeed::requestForYou() {
	_requestId = _api.request(MTPfeed_GetForYou(
		MTP_flags(0),
		MTPstring(), // query
		MTP_int(kPerPage)
	)).done([=](const MTPfeed_ForYouFeed &result) {
		_requestId = 0;
		applyForYou(result.data());
	}).fail([=] {
		_requestId = 0;
	}).send();
}

bool NewsFeed::loading() const {
	return _requestId != 0;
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
	auto page = NewsFeedPage();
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

void NewsFeed::applyForYou(const MTPDfeed_forYouFeed &data) {
	const auto owner = &_session->data();
	owner->processUsers(data.vusers());
	owner->processChats(data.vchats());

	const auto &items = data.vitems().v;
	auto page = NewsFeedPage();
	page.ids.reserve(items.size());
	for (const auto &feedItem : items) {
		feedItem.match([&](const MTPDfeedItemMessage &fields) {
			const auto &message = fields.vmessage();
			const auto id = FullMsgId(
				PeerFromMessage(message),
				IdFromMessage(message));
			if (_delivered.contains(id)) {
				return;
			}
			const auto item = owner->addNewMessage(
				message,
				MessageFlags(),
				NewMessageType::Existing);
			if (item && _delivered.emplace(item->fullId()).second) {
				page.ids.push_back(item->fullId());
			}
		}, [](const auto &) {});
	}
	if (items.isEmpty()) {
		_full = true;
	}
	page.advanced = !page.ids.empty();
	_pages.fire(std::move(page));
}

NewsReadMark::NewsReadMark(not_null<ApiWrap*> api)
: _session(&api->session())
, _api(&api->instance())
, _retryTimer([=] { send(); }) {
}

Data::MessagePosition NewsReadMark::readTill() const {
	return std::max({ _mark, _sent.till, _pending.till });
}

rpl::producer<Data::MessagePosition> NewsReadMark::readTillChanges() const {
	return _readTillChanges.events();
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
		|| till <= readTill()) {
		return;
	}
	_pending.till = till;
	_pending.channels.merge(channels.begin(), channels.end());
	send();
	_readTillChanges.fire_copy(till);
}

void NewsReadMark::applyMark(Data::MessagePosition mark) {
	if (!mark || mark <= _mark) {
		return;
	}
	const auto was = readTill();
	_mark = mark;
	if (_pending.till && _pending.till <= _mark) {
		_pending = Read();
		_retryTimer.cancel();
		_retryDelay = 0;
	}
	const auto now = readTill();
	if (now > was) {
		_readTillChanges.fire_copy(now);
	}
}

void NewsReadMark::send() {
	if (_requestId || _retryTimer.isActive()) {
		return;
	} else if (_pending.till <= _mark) {
		_pending = Read();
		return;
	}
	_sent = base::take(_pending);
	_requestId = _api.request(MTPfeed_ReadFeed(
		MTP_int(kAddedFeedFilterId),
		PositionToMTP(_sent.till)
	)).done([=](const MTPUpdates &result) {
		sendDone(result);
	}).fail([=] {
		sendFail();
	}).send();
}

void NewsReadMark::sendDone(const MTPUpdates &result) {
	_mark = std::max(_mark, _sent.till);
	const auto done = base::take(_sent);
	_retryDelay = 0;
	_session->api().applyUpdates(result);
	RefreshReadChannels(_session, done.channels);
	_requestId = 0;
	send();
}

void NewsReadMark::sendFail() {
	_requestId = 0;
	const auto failed = base::take(_sent);
	if (failed.till > _mark) {
		_pending.till = std::max(_pending.till, failed.till);
		_pending.channels.merge(
			failed.channels.begin(),
			failed.channels.end());
	}
	if (_pending.till <= _mark) {
		_pending = Read();
		_retryDelay = 0;
		return;
	}
	_retryDelay = _retryDelay
		? std::min(_retryDelay * 2, kReadRetryDelayMax)
		: kReadRetryDelay;
	_retryTimer.callOnce(_retryDelay);
}

} // namespace Api
