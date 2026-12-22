/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

class PeerData;

namespace Data {
class Thread;
} // namespace Data

namespace Dialogs {

struct ChatToDelete {
	not_null<PeerData*> peer;
	bool revoke = false;
};

void DeleteChatsWithUndo(
	std::vector<ChatToDelete> chats,
	Fn<void()> beforeDelete = nullptr);

void DeleteThreadWithUndo(not_null<Data::Thread*> thread);

} // namespace Dialogs
