#include "secret_chats/secret_chats_rekey.h"

#include "secret_chats/secret_chats_encryption.h"

namespace SecretChats {

PreparedRekey::PreparedRekey(const ChatState &state)
: accepting(state.rekeyState == RekeyState::Accepting)
, exchangeId(accepting ? state.rekeyExchangeId : 0)
, prime(state.dhPrime)
, g(state.dhG)
, version(state.dhVersion) {
}

PreparedRekey::~PreparedRekey() {
	WipeAndClear(secret);
}

namespace Rekey {
namespace {

constexpr auto kRekeyAfterUses = 100;
constexpr auto kRekeyAfterAge = TimeId(7 * 24 * 60 * 60);
constexpr auto kRekeyInboundFallback = 120;
constexpr auto kRekeyMinLayer = 20;

} // namespace

bool Due(const ChatState &state, TimeId now) {
	if (state.state != State::Ready
		|| state.rekeyState != RekeyState::None
		|| !state.oldKey.isEmpty()
		|| state.hisLayer < kRekeyMinLayer) {
		return false;
	}
	const auto used = state.keyOutCount + state.keyInCount;
	const auto age = now - state.keyCreatedAt;
	return (state.keyOutCount > 0
			&& (used > kRekeyAfterUses || age > kRekeyAfterAge))
		|| (state.keyInCount >= kRekeyInboundFallback);
}

Request ResolveRequest(const ChatState &state, int64 id) {
	if (state.rekeyState == RekeyState::Requested) {
		return (id < state.rekeyExchangeId)
			? Request::KeepLocal
			: (id == state.rekeyExchangeId)
			? Request::CancelBoth
			: Request::ReuseExponent;
	} else if (state.rekeyState == RekeyState::Accepted
		&& id != state.rekeyExchangeId) {
		return Request::Supersede;
	}
	return (state.rekeyState == RekeyState::None)
		? Request::Accept
		: Request::Ignore;
}

void BeginAccept(ChatState &state, int64 id, const QByteArray &ga) {
	state.rekeyExchangeId = id;
	state.rekeyGaOrB = ga;
	state.rekeyState = RekeyState::Accepting;
}

bool CanApply(const ChatState &state, const PreparedRekey &prepared) {
	return state.state == State::Ready
		&& (prepared.accepting
			? (state.rekeyState == RekeyState::Accepting
				&& state.rekeyExchangeId == prepared.exchangeId)
			: (state.rekeyState == RekeyState::None));
}

bool ApplyPrepared(ChatState &state, const PreparedRekey &prepared) {
	state.dhPrime = prepared.prime;
	state.dhG = prepared.g;
	state.dhVersion = prepared.version;
	if (prepared.accepting) {
		return AcceptKey(state, prepared.exchangeId, prepared.secret);
	}
	state.rekeyExchangeId = prepared.exchangeId;
	state.rekeyExponent = prepared.secret;
	state.rekeyGaOrB = prepared.publicValue;
	state.rekeyState = RekeyState::Requested;
	return true;
}

bool AcceptKey(ChatState &state, int64 id, QByteArray key) {
	state.rekeyExchangeId = id;
	if (key.isEmpty()) {
		return false;
	}
	state.rekeyKey = std::move(key);
	state.rekeyKeyFingerprint = KeyFingerprint(
		bytes::make_span(state.rekeyKey));
	state.rekeyState = RekeyState::Accepted;
	state.rekeyGaOrB = {};
	return true;
}

bool AwaitingAccept(const ChatState &state, int64 id) {
	return state.rekeyState == RekeyState::Requested
		&& state.rekeyExchangeId == id;
}

bool BeginCommit(ChatState &state, QByteArray key, uint64 fingerprint) {
	if (KeyFingerprint(bytes::make_span(key)) != fingerprint) {
		WipeAndClear(key);
		return false;
	}
	state.rekeyKey = std::move(key);
	state.rekeyKeyFingerprint = fingerprint;
	state.rekeyState = RekeyState::Committing;
	WipeAndClear(state.rekeyExponent);
	state.rekeyGaOrB = {};
	return true;
}

Commit CheckCommit(const ChatState &state, int64 id, uint64 fingerprint) {
	if (state.rekeyState != RekeyState::Accepted
		|| state.rekeyExchangeId != id) {
		return Commit::Ignore;
	}
	return (fingerprint == state.rekeyKeyFingerprint)
		? Commit::Adopt
		: Commit::Discard;
}

bool CanAbort(const ChatState &state, int64 id) {
	return state.rekeyExchangeId == id
		&& (state.rekeyState == RekeyState::Requested
			|| state.rekeyState == RekeyState::Accepting
			|| state.rekeyState == RekeyState::Accepted);
}

void Clear(ChatState &state) {
	state.rekeyState = RekeyState::None;
	state.rekeyExchangeId = 0;
	WipeAndClear(state.rekeyExponent);
	state.rekeyGaOrB = {};
	WipeAndClear(state.rekeyKey);
	state.rekeyKeyFingerprint = 0;
}

void ResetUsage(ChatState &state, TimeId now) {
	state.keyCreatedAt = now;
	state.keyOutCount = 0;
	state.keyInCount = 0;
}

void Adopt(ChatState &state, TimeId now) {
	Expects(state.rekeyKey.size() == kKeySize);

	WipeAndClear(state.oldKey);
	state.oldKey = state.key;
	state.oldKeyFingerprint = state.keyFingerprint;
	state.key = std::exchange(state.rekeyKey, QByteArray());
	state.keyFingerprint = std::exchange(state.rekeyKeyFingerprint, 0);
	ResetUsage(state, now);
	Clear(state);
}

void CountInbound(ChatState &state, uint64 fingerprint) {
	if (fingerprint && fingerprint == state.keyFingerprint) {
		++state.keyInCount;
		const auto oldKeyOutSeqNo = std::max(
			0,
			state.outSeqNo - state.keyOutCount);
		if (state.pendingInbound.empty()
			&& state.hisInSeqNo >= oldKeyOutSeqNo) {
			WipeAndClear(state.oldKey);
			state.oldKeyFingerprint = 0;
		}
	}
}

const QByteArray *InboundKey(const ChatState &state, uint64 fingerprint) {
	if (fingerprint == state.keyFingerprint) {
		return &state.key;
	} else if (!state.oldKey.isEmpty()
		&& fingerprint == state.oldKeyFingerprint) {
		return &state.oldKey;
	} else if (state.rekeyState == RekeyState::Accepted
		&& fingerprint == state.rekeyKeyFingerprint) {
		return &state.rekeyKey;
	}
	return nullptr;
}

} // namespace Rekey
} // namespace SecretChats
