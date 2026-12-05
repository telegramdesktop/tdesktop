/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

class ChannelData;

namespace Main {
class Session;
class SessionShow;
} // namespace Main

namespace Api {

struct NewsHiddenChannelsSlice {
	std::vector<not_null<ChannelData*>> channels;
	QString nextOffset;
	int total = 0;
};

mtpRequestId RequestNewsHiddenChannels(
	not_null<Main::Session*> session,
	const QString &query,
	const QString &offset,
	int limit,
	Fn<void(NewsHiddenChannelsSlice&&)> done,
	Fn<void()> fail = nullptr);

void SetNewsChannelHidden(
	std::shared_ptr<Main::SessionShow> show,
	not_null<ChannelData*> channel,
	bool hidden,
	Fn<void()> done = nullptr);

} // namespace Api
