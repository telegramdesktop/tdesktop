/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "data/data_secret_chat.h"

#include "data/data_changes.h"
#include "data/data_user.h"
#include "main/main_session.h"
#include "secret_chats/secret_chats_store.h"

SecretChatData::SecretChatData(not_null<Data::Session*> owner, PeerId id)
: PeerData(owner, id) {
	Expects(peerIsSecretChat(id));
}

void SecretChatData::setUser(not_null<UserData*> user) {
	Expects(_user == nullptr || _user == user);

	if (_user == user) {
		return;
	}
	_user = user;
	changeColorIndex(user->colorIndex());

	setLoadedStatus(LoadedStatus::Full);
}

void SecretChatData::setOut(bool out) {
	if (out) {
		_flags.add(Flag::Out);
	} else {
		_flags.remove(Flag::Out);
	}
}

void SecretChatData::setState(SecretChatState state) {
	const auto all = Flag::Pending | Flag::Ready | Flag::Closed;
	const auto value = (state == SecretChatState::Pending)
		? Flag::Pending
		: (state == SecretChatState::Ready)
		? Flag::Ready
		: Flag::Closed;
	if ((flags() & all) == value) {
		return;
	}
	_flags.set((flags() & ~all) | value);

	session().changes().peerUpdated(this, Data::PeerUpdate::Flag::Rights);
}

SecretChatState SecretChatData::state() const {
	const auto current = flags();
	if (current & Flag::Pending) {
		return SecretChatState::Pending;
	} else if (current & Flag::Ready) {
		return SecretChatState::Ready;
	} else if (current & Flag::Closed) {
		return SecretChatState::Closed;
	}
	Unexpected("State flags in SecretChatData::state.");
}

void SecretChatData::setKeyHash(const QByteArray &keyHash) {
	Expects(keyHash.isEmpty() || keyHash.size() == 36);

	_keyHash = keyHash;
}

void SecretChatData::setLayer(int layer) {
	_layer = layer;
}

SecretChatId SecretChatIdOf(const SecretChats::ChatState &state) {
	return secretChatIdFromRawId(state.rawId);
}
