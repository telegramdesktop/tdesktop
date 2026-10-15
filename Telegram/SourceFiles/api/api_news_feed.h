/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/timer.h"
#include "data/data_messages.h"
#include "mtproto/sender.h"

class ApiWrap;

namespace Main {
class Session;
} // namespace Main

namespace Api {

enum class NewsFeedType : uchar {
	ForYou,
	Added,
};

struct NewsFeedPage {
	MessageIdsList ids;
	bool advanced = false;
};

class NewsFeed final {
public:
	NewsFeed(not_null<Main::Session*> session, NewsFeedType type);

	void requestNext();

	[[nodiscard]] bool loading() const;
	[[nodiscard]] bool full() const;
	[[nodiscard]] rpl::producer<NewsFeedPage> pages() const;

private:
	void requestForYou();
	void applyPage(const MTPDfeed_feedMessages &data);
	void applyForYou(const MTPDfeed_forYouFeed &data);

	const not_null<Main::Session*> _session;
	const NewsFeedType _type;
	MTP::Sender _api;
	Data::MessagePosition _offset;
	base::flat_set<FullMsgId> _delivered;
	mtpRequestId _requestId = 0;
	bool _full = false;
	rpl::event_stream<NewsFeedPage> _pages;

};

class NewsReadMark final {
public:
	explicit NewsReadMark(not_null<ApiWrap*> api);

	[[nodiscard]] Data::MessagePosition readTill() const;
	[[nodiscard]] rpl::producer<Data::MessagePosition> readTillChanges() const;

	void applyServerMark(const MTPFeedPosition &position);
	void apply(const MTPDupdateReadFeed &data);
	void read(
		Data::MessagePosition till,
		const base::flat_set<PeerId> &channels);

private:
	struct Read {
		Data::MessagePosition till;
		base::flat_set<PeerId> channels;
	};

	void applyMark(Data::MessagePosition mark);
	void send();
	void sendDone(const MTPUpdates &result);
	void sendFail();

	const not_null<Main::Session*> _session;
	MTP::Sender _api;
	Data::MessagePosition _mark;
	Read _pending;
	Read _sent;
	mtpRequestId _requestId = 0;
	base::Timer _retryTimer;
	crl::time _retryDelay = 0;
	rpl::event_stream<Data::MessagePosition> _readTillChanges;

};

} // namespace Api
