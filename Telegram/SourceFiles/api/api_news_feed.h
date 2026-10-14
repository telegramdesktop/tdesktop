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

struct NewsFeedPage {
	MessageIdsList ids;
	bool advanced = false;
};

class NewsFeed final {
public:
	explicit NewsFeed(not_null<Main::Session*> session);

	void requestNext();

	[[nodiscard]] bool loading() const;
	[[nodiscard]] bool full() const;
	[[nodiscard]] rpl::producer<NewsFeedPage> pages() const;

private:
	void applyPage(const MTPDfeed_feedMessages &data);

	const not_null<Main::Session*> _session;
	MTP::Sender _api;
	Data::MessagePosition _offset;
	mtpRequestId _requestId = 0;
	bool _full = false;
	rpl::event_stream<NewsFeedPage> _pages;

};

} // namespace Api
