/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "data/data_peer.h"

namespace SecretChats {
struct ChatState;
} // namespace SecretChats

enum class SecretChatDataFlag {
	Out = (1 << 0),
	Pending = (1 << 1),
	Ready = (1 << 2),
	Closed = (1 << 3),
};
inline constexpr bool is_flag_type(SecretChatDataFlag) { return true; };
using SecretChatDataFlags = base::flags<SecretChatDataFlag>;

enum class SecretChatState : uchar {
	Pending,
	Ready,
	Closed,
};

class SecretChatData final : public PeerData {
public:
	using Flag = SecretChatDataFlag;
	using Flags = Data::Flags<SecretChatDataFlags>;

	SecretChatData(not_null<Data::Session*> owner, PeerId id);

	[[nodiscard]] SecretChatId secretChatId() const {
		return peerToSecretChat(id);
	}
	[[nodiscard]] int32 rawId() const {
		return rawIdFromSecretChatId(secretChatId());
	}

	void setUser(not_null<UserData*> user);
	[[nodiscard]] UserData *user() const {
		return _user;
	}
	[[nodiscard]] bool valid() const {
		return _user != nullptr;
	}

	[[nodiscard]] auto flags() const {
		return _flags.current();
	}
	[[nodiscard]] auto flagsValue() const {
		return _flags.value();
	}

	void setOut(bool out);
	[[nodiscard]] bool out() const {
		return flags() & Flag::Out;
	}

	void setState(SecretChatState state);
	[[nodiscard]] SecretChatState state() const;

	void setKeyHash(const QByteArray &keyHash);
	[[nodiscard]] QByteArray keyHash() const {
		return _keyHash.current();
	}
	[[nodiscard]] rpl::producer<QByteArray> keyHashValue() const {
		return _keyHash.value();
	}

	void setLayer(int layer);
	[[nodiscard]] int layer() const {
		return _layer;
	}

private:
	UserData *_user = nullptr;
	Flags _flags;
	rpl::variable<QByteArray> _keyHash;
	int _layer = 0;

};

[[nodiscard]] SecretChatId SecretChatIdOf(
	const SecretChats::ChatState &state);
