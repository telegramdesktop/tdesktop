/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "secret_chats/secret_chats_store.h"

class History;
class UserData;
class SecretChatData;

namespace Main {
class Session;
} // namespace Main

namespace SecretChats {

class Instance;

class Chat final {
public:
	Chat(not_null<Instance*> owner, ChatState &&state);
	~Chat();

	[[nodiscard]] SecretChatId id() const {
		return _state.id();
	}
	[[nodiscard]] int32 rawId() const {
		return _state.rawId;
	}
	[[nodiscard]] const ChatState &state() const {
		return _state;
	}
	[[nodiscard]] not_null<SecretChatData*> peer() const {
		return _peer;
	}
	[[nodiscard]] not_null<UserData*> user() const;

	void resume();

	void sendRequest();
	void sendAccept();
	void apply(const MTPEncryptedChat &chat);
	void discard(bool deleteHistory);

private:
	[[nodiscard]] Main::Session &session() const;

	void applyWaiting(const MTPDencryptedChatWaiting &data);
	void applyReady(const MTPDencryptedChat &data);
	void applyDiscarded(const MTPDencryptedChatDiscarded &data);
	void becomeReady();
	void markClosed();
	void failAndDiscard(const QString &reason);
	void sendDiscard();
	void checkStillExists();
	void clearHandshake();
	void persist();
	void syncPeer();
	void materializeHistory();

	const not_null<Instance*> _owner;
	ChatState _state;
	SecretChatData *_peer = nullptr;
	mtpRequestId _requestId = 0;

};

} // namespace SecretChats
