#pragma once

#include "secret_chats/secret_chats_store.h"

namespace SecretChats {

struct PreparedRekey {
	explicit PreparedRekey(const ChatState &state);
	~PreparedRekey();

	bool accepting = false;
	int64 exchangeId = 0;
	QByteArray publicValue;
	QByteArray secret;
	QByteArray prime;
	int g = 0;
	int version = 0;
};

namespace Rekey {

enum class Request {
	Accept,
	KeepLocal,
	CancelBoth,
	ReuseExponent,
	Supersede,
	Ignore,
};

enum class Commit {
	Ignore,
	Discard,
	Adopt,
};

[[nodiscard]] bool Due(const ChatState &state, TimeId now);
[[nodiscard]] Request ResolveRequest(const ChatState &state, int64 id);
void BeginAccept(ChatState &state, int64 id, const QByteArray &ga);
[[nodiscard]] bool CanApply(
		const ChatState &state,
		const PreparedRekey &prepared);
[[nodiscard]] bool ApplyPrepared(
		ChatState &state,
		const PreparedRekey &prepared);
[[nodiscard]] bool AcceptKey(ChatState &state, int64 id, QByteArray key);
[[nodiscard]] bool AwaitingAccept(const ChatState &state, int64 id);
[[nodiscard]] bool BeginCommit(
		ChatState &state,
		QByteArray key,
		uint64 fingerprint);
[[nodiscard]] Commit CheckCommit(
		const ChatState &state,
		int64 id,
		uint64 fingerprint);
[[nodiscard]] bool CanAbort(const ChatState &state, int64 id);
void Clear(ChatState &state);
void ResetUsage(ChatState &state, TimeId now);
void Adopt(ChatState &state, TimeId now);
void CountInbound(ChatState &state, uint64 fingerprint);
[[nodiscard]] const QByteArray *InboundKey(
		const ChatState &state,
		uint64 fingerprint);

} // namespace Rekey
} // namespace SecretChats
