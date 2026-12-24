/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

class PeerData;

namespace Main {
class Session;
} // namespace Main

namespace Window {
class SessionController;
} // namespace Window

namespace Ui {
class RpWidget;
} // namespace Ui

namespace Api {

void RemoveChatFilter(
	not_null<Main::Session*> session,
	FilterId filterId,
	const std::vector<not_null<PeerData*>> &leave,
	Fn<void()> done,
	Fn<void()> fail);

class RemoveComplexChatFilter final {
public:
	RemoveComplexChatFilter();

	void request(
		base::weak_qptr<Ui::RpWidget> widget,
		base::weak_ptr<Window::SessionController> weak,
		FilterId id);

private:
	FilterId _removingId = 0;
	mtpRequestId _removingRequestId = 0;

};

} // namespace Api
