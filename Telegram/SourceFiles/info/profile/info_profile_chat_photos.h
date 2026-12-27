/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

class PeerData;
struct FullMsgId;

namespace Window {
class SessionController;
} // namespace Window

namespace Info::Profile {

[[nodiscard]] rpl::producer<FullMsgId> PreviousChatPhotoValue(
	not_null<PeerData*> peer);
void OpenChatPhoto(
	not_null<Window::SessionController*> controller,
	FullMsgId id);

} // namespace Info::Profile
