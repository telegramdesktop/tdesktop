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

namespace Dialogs {

void RemoveFolderWithUndo(
	not_null<Main::Session*> session,
	FilterId id,
	std::vector<not_null<PeerData*>> leave);

} // namespace Dialogs
