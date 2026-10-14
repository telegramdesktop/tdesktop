/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "data/data_messages.h"
#include "mtproto/sender.h"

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

} // namespace Api
