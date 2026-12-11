#include "secret_chats/secret_chats_chat_rekey.h"

#include "base/call_delayed.h"
#include "base/random.h"
#include "base/unixtime.h"
#include "main/main_session.h"
#include "mtproto/mtproto_dh_utils.h"
#include "secret_chats/secret_chats_chat.h"
#include "secret_chats/secret_chats_encryption.h"
#include "secret_chats/secret_chats_instance.h"
#include "secret_scheme.h"

namespace SecretChats {
void Chat::maybeRekey() {
	if (_state.state != State::Ready
		|| _state.rekeyState != RekeyState::None
		|| !_state.oldKey.isEmpty()
		|| _rekeyConfigPending
		|| _state.hisLayer < kRekeyMinLayer) {
		return;
	}
	const auto used = _state.keyOutCount + _state.keyInCount;
	const auto age = base::unixtime::now() - _state.keyCreatedAt;
	const auto due = (_state.keyOutCount > 0
			&& (used > kRekeyAfterUses || age > kRekeyAfterAge))
		|| (_state.keyInCount >= kRekeyInboundFallback);
	if (due) {
		initiateRekey();
	}
}

void Chat::initiateRekey() {
	if (_state.state != State::Ready
		|| _state.rekeyState != RekeyState::None
		|| _rekeyConfigPending
		|| _preparedRekey) {
		return;
	}
	_rekeyConfigPending = true;
	const auto generation = _rekeyConfigGeneration;
	const auto owner = _owner;
	const auto rawId = _state.rawId;
	owner->withDhConfig(
		[=](
			const DhConfig &config, bytes::const_span random) {
		if (const auto chat = owner->chatByRawId(rawId)) {
			chat->continueRekeyInitiation(config, random, generation);
		}
	},
		[=](const QString &error) {
		LOG(
			("SecretChats Error: dhConfig "
				"for rekey in chat %1 failed: %2"
			).arg(
				rawId
			).arg(error));
		if (const auto chat = owner->chatByRawId(rawId)) {
			if (generation == chat->_rekeyConfigGeneration) {
				chat->_rekeyConfigPending = false;
				if (chat->_state.state == State::Ready
					&& chat->_state.rekeyState == RekeyState::Accepting) {
					chat->continueRekeyAccept();
				}
			}
		}
	});
}

void Chat::continueRekeyInitiation(
		const DhConfig &config,
		bytes::const_span random,
		uint64 generation) {
	if (generation != _rekeyConfigGeneration) {
		return;
	}
	if (_state.rekeyState == RekeyState::Accepting) {
		acceptRekeyWith(config, random, generation);
		return;
	}
	_rekeyConfigPending = false;
	if (_state.state != State::Ready
		|| _state.rekeyState != RekeyState::None
		|| !_state.oldKey.isEmpty()
		|| !(_state.hisLayer >= kRekeyMinLayer)) {
		return;
	}
	const auto used = _state.keyOutCount + _state.keyInCount;
	const auto age = base::unixtime::now() - _state.keyCreatedAt;
	const auto due = (_state.keyOutCount > 0
			&& (used > kRekeyAfterUses || age > kRekeyAfterAge))
		|| (_state.keyInCount >= kRekeyInboundFallback);
	if (!due) {
		return;
	}
	prepareRekey(config, random);
}

void Chat::prepareRekey(
		const DhConfig &config,
		bytes::const_span random) {
	auto prepared = std::make_unique<PreparedRekey>();
	prepared->accepting = (_state.rekeyState == RekeyState::Accepting);
	prepared->exchangeId = prepared->accepting
		? _state.rekeyExchangeId
		: base::RandomValue<int64>();
	prepared->prime = _state.dhPrime;
	prepared->g = _state.dhG;
	prepared->version = _state.dhVersion;
	if (prepared->prime.size() != kKeySize
		|| prepared->g < 2
		|| prepared->g > 7
		|| !MTP::IsPrimeAndGood(
			bytes::make_span(prepared->prime),
			prepared->g)) {
		prepared->prime = QByteArray(
			reinterpret_cast<const char*>(config.p.data()),
			config.p.size());
		prepared->g = config.g;
		prepared->version = config.version;
	}
	auto modexp = MTP::CreateModExp(
		prepared->g,
		bytes::make_span(prepared->prime),
		random);
	prepared->publicValue = QByteArray(
		reinterpret_cast<const char*>(modexp.modexp.data()),
		modexp.modexp.size());
	if (prepared->accepting) {
		auto computed = MTP::CreateAuthKey(
			bytes::make_span(_state.rekeyGaOrB),
			modexp.randomPower,
			bytes::make_span(prepared->prime));
		if (!computed.empty()) {
			prepared->secret = LeftPaddedKey(std::move(computed));
		}
	} else {
		prepared->secret = QByteArray(
			reinterpret_cast<const char*>(modexp.randomPower.data()),
			modexp.randomPower.size());
	}
	bytes::set_with_const(modexp.randomPower, gsl::byte());
	_preparedRekey = std::move(prepared);
	commitPreparedRekey();
}

bool Chat::commitPreparedRekey() {
	auto prepared = std::move(_preparedRekey);
	if (!prepared || _state.state != State::Ready) {
		return false;
	}
	if (prepared->accepting) {
		if (_state.rekeyState != RekeyState::Accepting
			|| _state.rekeyExchangeId != prepared->exchangeId) {
			return false;
		}
	} else if (_state.rekeyState != RekeyState::None) {
		return false;
	}
	auto retryable = false;
	if (commitProtocolState(
		[&] { return queuePreparedRekey(*prepared); },
		&retryable)) {
		return true;
	}
	if (retryable) {
		_preparedRekey = std::move(prepared);
		_owner->scheduleChatStorageRetry(id());
	} else {
		LOG(("SecretChats Error: could not persist rekey %1 in chat %2."
			).arg(prepared->exchangeId)
			.arg(_state.rawId));
	}
	return false;
}

bool Chat::queuePreparedRekey(const PreparedRekey &prepared) {
	_state.dhPrime = prepared.prime;
	_state.dhG = prepared.g;
	_state.dhVersion = prepared.version;
	_state.rekeyExchangeId = prepared.exchangeId;
	if (prepared.accepting) {
		if (prepared.secret.isEmpty()) {
			abortRekey(u"Bad g_a in requestKey."_q);
			return true;
		}
		_state.rekeyKey = prepared.secret;
		_state.rekeyKeyFingerprint = KeyFingerprint(
			bytes::make_span(_state.rekeyKey));
		_state.rekeyState = RekeyState::Accepted;
		_state.rekeyGaOrB = {};
		LOG(("SecretChats Info: accepted rekey %1 in chat %2, "
			"fingerprint %3."
			).arg(prepared.exchangeId)
			.arg(_state.rawId)
			.arg(_state.rekeyKeyFingerprint));
		return sendServiceAction(
			SecretApi::MTP_decryptedMessageActionAcceptKey(
				MTP_long(prepared.exchangeId),
				MTP_bytes(prepared.publicValue),
				MTP_long(_state.rekeyKeyFingerprint)));
	}
	_state.rekeyExponent = prepared.secret;
	_state.rekeyGaOrB = prepared.publicValue;
	_state.rekeyState = RekeyState::Requested;
	LOG(("SecretChats Info: requesting rekey %1 in chat %2."
		).arg(prepared.exchangeId)
		.arg(_state.rawId));
	return sendServiceAction(
		SecretApi::MTP_decryptedMessageActionRequestKey(
			MTP_long(prepared.exchangeId),
			MTP_bytes(prepared.publicValue)));
}

void Chat::applyRekeyAccept(
		int64 exchangeId,
		const QByteArray &gb,
		uint64 fingerprint) {
	if (_state.rekeyState != RekeyState::Requested
		|| _state.rekeyExchangeId != exchangeId) {
		LOG(
			("SecretChats Info: "
			"acceptKey for unknown exchange %1 in chat %2, "
			"ignoring."
			).arg(
				exchangeId
			).arg(_state.rawId));
		return;
	}
	auto computed = MTP::CreateAuthKey(
		bytes::make_span(gb),
		bytes::make_span(_state.rekeyExponent),
		bytes::make_span(_state.dhPrime));
	if (computed.empty()) {
		abortRekey(u"Bad g_b in acceptKey."_q);
		return;
	}
	auto key = LeftPaddedKey(std::move(computed));
	const auto computedFingerprint = KeyFingerprint(
		bytes::make_span(
		key));
	if (computedFingerprint != fingerprint) {
		WipeAndClear(key);
		abortRekey(u"Key fingerprint mismatch in acceptKey."_q);
		return;
	}
	_state.rekeyKey = std::move(key);
	_state.rekeyKeyFingerprint = computedFingerprint;
	_state.rekeyState = RekeyState::Committing;
	WipeAndClear(_state.rekeyExponent);
	_state.rekeyGaOrB = {};

	if (!sendServiceAction(SecretApi::MTP_decryptedMessageActionCommitKey(
			MTP_long(exchangeId),
			MTP_long(computedFingerprint)))) {
		LOG(("SecretChats Error: did not commit rekey %1 in chat %2: "
			"the "
			"state did not reach the disk.").arg(
				exchangeId
			).arg(_state.rawId));
		return;
	}
	finishRekeyCommit();
}

void Chat::finishRekeyCommit() {
	Expects(_state.rekeyState == RekeyState::Committing);

	LOG(
		("SecretChats Info: committed rekey %1 in chat %2, "
			"fingerprint %3."
		).arg(
			_state.rekeyExchangeId
		).arg(
			_state.rawId
		).arg(_state.rekeyKeyFingerprint));
	adoptRekeyKey();
}

void Chat::adoptRekeyKey() {
	Expects(_state.rekeyKey.size() == kKeySize);

	WipeAndClear(_state.oldKey);
	_state.oldKey = _state.key;
	_state.oldKeyFingerprint = _state.keyFingerprint;
	_state.key = base::take(_state.rekeyKey);
	_state.keyFingerprint = std::exchange(_state.rekeyKeyFingerprint, 0);
	_state.keyCreatedAt = base::unixtime::now();
	_state.keyOutCount = 0;
	_state.keyInCount = 0;
	clearRekey();
	afterProtocolCommit([this] { _owner->replayDeferredInbound(id()); });
}

void Chat::abortRekey(const QString &reason) {
	LOG(("SecretChats Error: rekey %1 aborted in chat %2: %3"
		).arg(
			_state.rekeyExchangeId
		).arg(
			_state.rawId
		).arg(reason));
	const auto exchangeId = _state.rekeyExchangeId;
	clearRekey();
	sendServiceAction(
		SecretApi::MTP_decryptedMessageActionAbortKey(
			MTP_long(exchangeId)));
}

void Chat::applyRekeyRequest(int64 exchangeId, const QByteArray &ga) {
	if (_state.rekeyState == RekeyState::Requested) {
		if (exchangeId < _state.rekeyExchangeId) {
			LOG(("SecretChats Info: "
				"rekey collision, ours %1 wins over %2 in "
				"chat %3."
				).arg(
					_state.rekeyExchangeId
				).arg(
					exchangeId
				).arg(_state.rawId));
		} else if (exchangeId == _state.rekeyExchangeId) {
			LOG(("SecretChats Info: "
				"rekey collision with equal ids %1 in chat "
				"%2, both lost."
				).arg(
					exchangeId
				).arg(_state.rawId));
			clearRekey();
			persist();
		} else {
			LOG(("SecretChats Info: "
				"rekey collision, theirs %1 wins over %2 in "
				"chat %3."
				).arg(
					exchangeId
				).arg(
					_state.rekeyExchangeId
				).arg(_state.rawId));
			acceptRekeyReusingExponent(exchangeId, ga);
		}
		return;
	} else if (_state.rekeyState != RekeyState::None) {
		if (_state.rekeyState == RekeyState::Accepted
			&& exchangeId != _state.rekeyExchangeId) {
			LOG(("SecretChats Info: "
				"requestKey %1 supersedes accepted "
				"exchange %2 in chat %3."
				).arg(
					exchangeId)
				.arg(_state.rekeyExchangeId)
				.arg(_state.rawId));
			abortRekey(u"Superseded by new requestKey."_q);
		} else {
			LOG(
				("SecretChats Info: "
				"requestKey %1 during exchange %2 in chat %3, "
				"ignoring."
				).arg(
					exchangeId)
					.arg(_state.rekeyExchangeId)
					.arg(_state.rawId));
			return;
		}
	}
	_state.rekeyExchangeId = exchangeId;
	_state.rekeyGaOrB = ga;
	_state.rekeyState = RekeyState::Accepting;
	LOG(("SecretChats Info: accepting rekey %1 in chat %2."
		).arg(
			exchangeId
		).arg(_state.rawId));
	continueRekeyAccept();
}

void Chat::acceptRekeyReusingExponent(
		int64 exchangeId,
		const QByteArray &ga) {
	Expects(_state.rekeyState == RekeyState::Requested);

	auto exponent = base::take(_state.rekeyExponent);
	const auto gb = base::take(_state.rekeyGaOrB);
	auto computed = MTP::CreateAuthKey(
		bytes::make_span(ga),
		bytes::make_span(exponent),
		bytes::make_span(_state.dhPrime));
	WipeAndClear(exponent);
	_state.rekeyExchangeId = exchangeId;
	if (computed.empty()) {
		abortRekey(u"Bad g_a in requestKey."_q);
		return;
	}
	_state.rekeyKey = LeftPaddedKey(std::move(computed));
	_state.rekeyKeyFingerprint = KeyFingerprint(
		bytes::make_span(_state.rekeyKey));
	_state.rekeyState = RekeyState::Accepted;

	LOG(("SecretChats Info: accepted rekey %1 in chat %2, fingerprint %3."
		).arg(
			_state.rekeyExchangeId
		).arg(
			_state.rawId
		).arg(_state.rekeyKeyFingerprint));

	sendServiceAction(
		SecretApi::MTP_decryptedMessageActionAcceptKey(
			MTP_long(_state.rekeyExchangeId),
			MTP_bytes(gb),
			MTP_long(_state.rekeyKeyFingerprint)));
}

void Chat::applyRekeyAbort(int64 exchangeId) {
	const auto abortable = (_state.rekeyState == RekeyState::Requested)
		|| (_state.rekeyState == RekeyState::Accepting)
		|| (_state.rekeyState == RekeyState::Accepted);
	if (!abortable || _state.rekeyExchangeId != exchangeId) {
		LOG(("SecretChats Info: "
			"abortKey for unknown exchange %1 in chat %2, "
			"ignoring."
			).arg(
				exchangeId
			).arg(_state.rawId));
		return;
	}
	LOG(("SecretChats Info: peer aborted rekey %1 in chat %2."
		).arg(
			exchangeId
		).arg(_state.rawId));
	clearRekey();
	persist();
}

void Chat::continueRekeyAccept() {
	Expects(_state.rekeyState == RekeyState::Accepting);

	if (_afterProtocolCommit) {
		afterProtocolCommit(
			[=] {
			if (_state.state == State::Ready
				&& _state.rekeyState
					== RekeyState::Accepting) {
				continueRekeyAccept();
			}
		});
		return;
	}
	if (_preparedRekey) {
		if (_preparedRekey->accepting
			&& _preparedRekey->exchangeId == _state.rekeyExchangeId) {
			return;
		}
		_preparedRekey.reset();
	}
	if (_rekeyConfigPending) {
		return;
	}
	_rekeyConfigPending = true;
	const auto generation = _rekeyConfigGeneration;
	const auto owner = _owner;
	const auto rawId = _state.rawId;
	owner->withDhConfig(
		[=](
			const DhConfig &config, bytes::const_span random) {
		if (const auto chat = owner->chatByRawId(rawId)) {
			chat->acceptRekeyWith(config, random, generation);
		}
	},
		[=](const QString &error) {
		LOG(
			("SecretChats Error: dhConfig "
				"for rekey in chat %1 failed: %2"
			).arg(
				rawId
			).arg(error));
		if (const auto chat = owner->chatByRawId(rawId)) {
			if (generation == chat->_rekeyConfigGeneration) {
				chat->retryRekeyConfig();
			}
		}
	});
}

void Chat::retryRekeyConfig() {
	if (_state.state != State::Ready
		|| _state.rekeyState != RekeyState::Accepting) {
		_rekeyConfigPending = false;
		return;
	}
	_rekeyConfigRetrySeconds = std::clamp(
		_rekeyConfigRetrySeconds * 2,
		1,
		30);
	const auto generation = _rekeyConfigGeneration;
	base::call_delayed(
		_rekeyConfigRetrySeconds * 1000,
		[weak = base::make_weak(this), generation] {
			if (!weak || generation != weak->_rekeyConfigGeneration) {
				return;
			}
			weak->_rekeyConfigPending = false;
			if (weak->_state.state == State::Ready
				&& weak->_state.rekeyState == RekeyState::Accepting) {
				weak->continueRekeyAccept();
			}
		});
}

void Chat::acceptRekeyWith(
		const DhConfig &config,
		bytes::const_span random,
		uint64 generation) {
	if (generation != _rekeyConfigGeneration) {
		return;
	}
	_rekeyConfigRetrySeconds = 0;
	_rekeyConfigPending = false;
	if (_state.state != State::Ready
		|| _state.rekeyState != RekeyState::Accepting) {
		return;
	}
	prepareRekey(config, random);
}

void Chat::applyRekeyCommit(int64 exchangeId, uint64 fingerprint) {
	if (_state.rekeyState != RekeyState::Accepted
		|| _state.rekeyExchangeId != exchangeId) {
		LOG(
			("SecretChats Info: "
			"commitKey for unknown exchange %1 in chat %2, "
			"ignoring."
			).arg(
				exchangeId
			).arg(_state.rawId));
		return;
	} else if (fingerprint != _state.rekeyKeyFingerprint) {
		failAndDiscard(u"Key fingerprint mismatch in commitKey."_q);
		return;
	}
	LOG(("SecretChats Info: peer committed rekey %1 in chat %2."
		).arg(
			exchangeId
		).arg(_state.rawId));
	adoptRekeyKey();
	maybeSendNoop();
}

void Chat::maybeSendNoop() {
	const auto unsent = ranges::any_of(
		_state.outbox,
		[](const OutboxOp &op) { return !op.sent; });
	if (!unsent) {
		sendServiceAction(
			SecretApi::MTP_decryptedMessageActionNoop());
	}
}

void Chat::clearRekey() {
	afterProtocolCommit([this] { _preparedRekey.reset(); });
	_rekeyConfigPending = false;
	_rekeyConfigRetrySeconds = 0;
	++_rekeyConfigGeneration;
	_state.rekeyState = RekeyState::None;
	_state.rekeyExchangeId = 0;
	WipeAndClear(_state.rekeyExponent);
	_state.rekeyGaOrB = {};
	WipeAndClear(_state.rekeyKey);
	_state.rekeyKeyFingerprint = 0;
}

} // namespace SecretChats
