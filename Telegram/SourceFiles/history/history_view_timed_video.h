/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

namespace Window {
class SessionController;
} // namespace Window

namespace HistoryView {

void OpenTimedVideo(
	not_null<Window::SessionController*> controller,
	FullMsgId itemId,
	bool showDrawButton,
	TimeId timestamp);

} // namespace HistoryView
