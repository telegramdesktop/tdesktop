/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

class PeerData;

namespace ChatHelpers {
class Show;
} // namespace ChatHelpers

namespace Data {
class Thread;
} // namespace Data

namespace Dialogs {

struct ChatToDelete {
	not_null<PeerData*> peer;
	bool revoke = false;
	bool stopBot = false;
};

void DeleteChatsWithUndo(
	std::vector<ChatToDelete> chats,
	Fn<void()> confirmed = nullptr);

void DeleteManagedChatWithUndo(
	std::shared_ptr<ChatHelpers::Show> show,
	not_null<PeerData*> peer);

void DeleteThreadWithUndo(not_null<Data::Thread*> thread);

} // namespace Dialogs
