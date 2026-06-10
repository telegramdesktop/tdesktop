/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

namespace SecretChats {

enum class State : qint32 {
	Requesting = 0,
	Waiting = 1,
	Accepting = 2,
	Ready = 3,
	Closed = 4,
};

struct ChatState {
	int32 rawId = 0;
	uint64 accessHash = 0;
	UserId userId = 0;
	uint64 userAccessHash = 0;
	State state = State::Requesting;
	bool out = false;
	bool discardPending = false;
	bool discardWithHistory = false;
	bool mtprotoV2Seen = false;
	TimeId date = 0;
	int32 folderId = 0;
	int32 myLayer = 0;
	int32 hisLayer = 0;
	int32 ttl = 0;
	int32 inSeqNo = 0;
	int32 outSeqNo = 0;
	int32 hisInSeqNo = 0;
	QByteArray key;
	uint64 keyFingerprint = 0;
	QByteArray keyHash;

	QByteArray dhPrime;
	int32 dhG = 0;
	int32 dhVersion = 0;
	QByteArray exponent;
	QByteArray gaOrB;

	[[nodiscard]] SecretChatId id() const {
		return secretChatIdFromRawId(rawId);
	}
};

[[nodiscard]] QByteArray SerializeState(const ChatState &state);
[[nodiscard]] std::optional<ChatState> DeserializeState(
	const QByteArray &serialized);

} // namespace SecretChats
