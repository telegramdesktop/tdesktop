/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

namespace Ui {
class VerticalBlocks;
} // namespace Ui

namespace Window {
class SessionNavigation;
} // namespace Window

namespace Info::Profile {

void AddDirectMessages(
	Ui::VerticalBlocks &blocks,
	not_null<Window::SessionNavigation*> navigation,
	not_null<ChannelData*> channel,
	Fn<void()> editInBox = nullptr);

} // namespace Info::Profile
