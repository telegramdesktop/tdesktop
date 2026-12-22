#include "secret_chats/secret_chats_chat_rekey.h"

#include "base/bytes.h"
#include "base/call_delayed.h"
#include "base/random.h"
#include "base/unixtime.h"
#include "main/main_session.h"
#include "mtproto/mtproto_dh_utils.h"
#include "secret_chats/secret_chats_chat.h"
#include "secret_chats/secret_chats_dh_config.h"
#include "secret_chats/secret_chats_encryption.h"
#include "secret_chats/secret_chats_instance.h"
#include "secret_scheme.h"

namespace SecretChats {
namespace {

[[nodiscard]] Task<bool> ValidDhConfig(
		not_null<Main::Session*> session,
		const ChatState &state) {
	if (!HasDhConfig(state)) {
		co_return false;
	}
	co_return co_await CheckDhConfig(
		session,
		bytes::make_span(state.dhPrime),
		state.dhG);
}

} // namespace

bool HasDhConfig(const ChatState &state) {
	return state.dhPrime.size() == kKeySize
		&& state.dhG >= 2
		&& state.dhG <= 7;
}

Task<> Chat::maybeRekey() {
	if (!_rekeyConfigPending && Rekey::Due(_state, base::unixtime::now())) {
		co_await initiateRekey();
	}
}

Task<> Chat::initiateRekey() {
	if (_state.state != State::Ready
		|| _state.rekeyState != RekeyState::None
		|| _rekeyConfigPending
		|| _preparedRekey) {
		co_return;
	}
	if (co_await ValidDhConfig(&session(), _state)) {
		auto random = bytes::vector(kKeySize);
		bytes::set_random(random);
		const auto wipe = gsl::finally([&] {
			bytes::set_with_const(random, gsl::byte());
		});
		co_await prepareRekey(DhConfig{}, random);
		co_return;
	}
	_rekeyConfigPending = true;
	const auto generation = _rekeyConfigGeneration;
	const auto weak = base::make_weak(this);
	const auto rawId = _state.rawId;
	_owner->withDhConfig(
		[=](
			const DhConfig &config, bytes::const_span random) -> Task<> {
		if (const auto chat = weak.get()) {
			co_await chat->continueRekeyInitiation(
				config,
				random,
				generation);
		}
	},
		[=](const QString &error) {
		LOG(
			("SecretChats Error: dhConfig "
				"for rekey in chat %1 failed: %2"
			).arg(
				rawId
			).arg(error));
		if (const auto chat = weak.get()) {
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

Task<> Chat::continueRekeyInitiation(
		const DhConfig &config,
		bytes::const_span random,
		uint64 generation) {
	if (generation != _rekeyConfigGeneration) {
		co_return;
	}
	if (_state.rekeyState == RekeyState::Accepting) {
		co_await acceptRekeyWith(config, random, generation);
		co_return;
	}
	_rekeyConfigPending = false;
	if (!Rekey::Due(_state, base::unixtime::now())) {
		co_return;
	}
	co_await prepareRekey(config, random);
}

Task<> Chat::prepareRekey(
		const DhConfig &config,
		bytes::const_span random) {
	auto prepared = std::make_unique<PreparedRekey>(_state);
	if (!prepared->accepting) {
		prepared->exchangeId = base::RandomValue<int64>();
	}
	if (!config.p.empty()) {
		if (!co_await ValidDhConfig(&session(), _state)) {
			prepared->prime = QByteArray(
				reinterpret_cast<const char*>(config.p.data()),
				config.p.size());
			prepared->g = config.g;
			prepared->version = config.version;
		}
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
	co_await commitPreparedRekey();
}

Task<bool> Chat::commitPreparedRekey() {
	auto prepared = std::move(_preparedRekey);
	if (!prepared || !Rekey::CanApply(_state, *prepared)) {
		co_return false;
	}
	auto retryable = false;
	if (co_await commitProtocolState(
		[&]() -> Task<bool> {
			co_return co_await queuePreparedRekey(*prepared);
		},
		&retryable)) {
		co_return true;
	}
	if (retryable) {
		_preparedRekey = std::move(prepared);
		_owner->scheduleChatStorageRetry(id());
	} else {
		LOG(("SecretChats Error: could not persist rekey %1 in chat %2."
			).arg(prepared->exchangeId)
			.arg(_state.rawId));
	}
	co_return false;
}

Task<bool> Chat::queuePreparedRekey(const PreparedRekey &prepared) {
	if (!Rekey::ApplyPrepared(_state, prepared)) {
		co_await abortRekey(u"Bad g_a in requestKey."_q);
		co_return true;
	}
	if (prepared.accepting) {
		LOG(("SecretChats Info: accepted rekey %1 in chat %2, "
			"fingerprint %3."
			).arg(prepared.exchangeId)
			.arg(_state.rawId)
			.arg(_state.rekeyKeyFingerprint));
		co_return co_await sendServiceAction(
			SecretApi::MTP_decryptedMessageActionAcceptKey(
				MTP_long(prepared.exchangeId),
				MTP_bytes(prepared.publicValue),
				MTP_long(_state.rekeyKeyFingerprint)));
	}
	LOG(("SecretChats Info: requesting rekey %1 in chat %2."
		).arg(prepared.exchangeId)
		.arg(_state.rawId));
	co_return co_await sendServiceAction(
		SecretApi::MTP_decryptedMessageActionRequestKey(
			MTP_long(prepared.exchangeId),
			MTP_bytes(prepared.publicValue)));
}

Task<> Chat::applyRekeyAccept(
		int64 exchangeId,
		const QByteArray &gb,
		uint64 fingerprint) {
	if (!Rekey::AwaitingAccept(_state, exchangeId)) {
		LOG(
			("SecretChats Info: "
			"acceptKey for unknown exchange %1 in chat %2, "
			"ignoring."
			).arg(
				exchangeId
			).arg(_state.rawId));
		co_return;
	}
	auto computed = MTP::CreateAuthKey(
		bytes::make_span(gb),
		bytes::make_span(_state.rekeyExponent),
		bytes::make_span(_state.dhPrime));
	if (computed.empty()) {
		co_await abortRekey(u"Bad g_b in acceptKey."_q);
		co_return;
	}
	if (!Rekey::BeginCommit(
			_state,
			LeftPaddedKey(std::move(computed)),
			fingerprint)) {
		co_await abortRekey(u"Key fingerprint mismatch in acceptKey."_q);
		co_return;
	}

	if (!co_await sendServiceAction(
		SecretApi::MTP_decryptedMessageActionCommitKey(
			MTP_long(exchangeId),
			MTP_long(fingerprint)))) {
		LOG(("SecretChats Error: did not commit rekey %1 in chat %2: "
			"the "
			"state did not reach the disk.").arg(
				exchangeId
			).arg(_state.rawId));
		co_return;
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
	Rekey::Adopt(_state, base::unixtime::now());
	resetRekeyConfig();
	_protocol.defer([this] { return _owner->replayDeferredInbound(id()); });
}

Task<> Chat::abortRekey(const QString &reason) {
	LOG(("SecretChats Error: rekey %1 aborted in chat %2: %3"
		).arg(
			_state.rekeyExchangeId
		).arg(
			_state.rawId
		).arg(reason));
	const auto exchangeId = _state.rekeyExchangeId;
	clearRekey();
	co_await sendServiceAction(
		SecretApi::MTP_decryptedMessageActionAbortKey(
			MTP_long(exchangeId)));
}

Task<> Chat::applyRekeyRequest(int64 exchangeId, const QByteArray &ga) {
	using Request = Rekey::Request;
	switch (Rekey::ResolveRequest(_state, exchangeId)) {
	case Request::KeepLocal:
		LOG(("SecretChats Info: "
			"rekey collision, ours %1 wins over %2 in "
			"chat %3."
			).arg(
				_state.rekeyExchangeId)
			.arg(exchangeId)
			.arg(_state.rawId));
		co_return;
	case Request::CancelBoth:
		LOG(("SecretChats Info: "
			"rekey collision with equal ids %1 in chat "
			"%2, both lost."
			).arg(
				exchangeId)
			.arg(_state.rawId));
		clearRekey();
		co_await persist();
		co_return;
	case Request::ReuseExponent:
		LOG(("SecretChats Info: "
			"rekey collision, theirs %1 wins over %2 in "
			"chat %3."
			).arg(
				exchangeId)
			.arg(_state.rekeyExchangeId)
			.arg(_state.rawId));
		co_await acceptRekeyReusingExponent(exchangeId, ga);
		co_return;
	case Request::Supersede:
		LOG(("SecretChats Info: "
			"requestKey %1 supersedes accepted "
			"exchange %2 in chat %3."
			).arg(
				exchangeId)
			.arg(_state.rekeyExchangeId)
			.arg(_state.rawId));
		co_await abortRekey(u"Superseded by new requestKey."_q);
		break;
	case Request::Ignore:
		LOG(
			("SecretChats Info: "
			"requestKey %1 during exchange %2 in chat %3, "
			"ignoring."
			).arg(
				exchangeId)
				.arg(_state.rekeyExchangeId)
				.arg(_state.rawId));
		co_return;
	case Request::Accept:
		break;
	}
	Rekey::BeginAccept(_state, exchangeId, ga);
	LOG(("SecretChats Info: accepting rekey %1 in chat %2."
		).arg(
			exchangeId
		).arg(_state.rawId));
	continueRekeyAccept();
}

Task<> Chat::acceptRekeyReusingExponent(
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
	if (!Rekey::AcceptKey(
			_state,
			exchangeId,
			computed.empty()
				? QByteArray()
				: LeftPaddedKey(std::move(computed)))) {
		co_await abortRekey(u"Bad g_a in requestKey."_q);
		co_return;
	}

	LOG(("SecretChats Info: accepted rekey %1 in chat %2, fingerprint %3."
		).arg(
			_state.rekeyExchangeId
		).arg(
			_state.rawId
		).arg(_state.rekeyKeyFingerprint));

	co_await sendServiceAction(
		SecretApi::MTP_decryptedMessageActionAcceptKey(
			MTP_long(_state.rekeyExchangeId),
			MTP_bytes(gb),
			MTP_long(_state.rekeyKeyFingerprint)));
}

Task<> Chat::applyRekeyAbort(int64 exchangeId) {
	if (!Rekey::CanAbort(_state, exchangeId)) {
		LOG(("SecretChats Info: "
			"abortKey for unknown exchange %1 in chat %2, "
			"ignoring."
			).arg(
				exchangeId
			).arg(_state.rawId));
		co_return;
	}
	LOG(("SecretChats Info: peer aborted rekey %1 in chat %2."
		).arg(
			exchangeId
		).arg(_state.rawId));
	clearRekey();
	co_await persist();
}

void Chat::continueRekeyAccept() {
	Expects(_state.rekeyState == RekeyState::Accepting);

	if (_protocol.active()) {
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
	if (!HasDhConfig(_state)) {
		requestRekeyAcceptConfig();
		return;
	}
	const auto generation = _rekeyConfigGeneration;
	_rekeyConfigPending = post([=]() -> Task<> {
		if (_rekeyConfigGeneration != generation) {
			co_return;
		}
		_rekeyConfigPending = false;
		if (_state.state != State::Ready
			|| _state.rekeyState != RekeyState::Accepting) {
			co_return;
		}
		if (!co_await ValidDhConfig(&session(), _state)) {
			requestRekeyAcceptConfig();
			co_return;
		}
		auto random = bytes::vector(kKeySize);
		bytes::set_random(random);
		const auto wipe = gsl::finally([&] {
			bytes::set_with_const(random, gsl::byte());
		});
		co_await prepareRekey(DhConfig{}, random);
	});
}

void Chat::requestRekeyAcceptConfig() {
	_rekeyConfigPending = true;
	const auto generation = _rekeyConfigGeneration;
	const auto weak = base::make_weak(this);
	const auto rawId = _state.rawId;
	_owner->withDhConfig(
		[=](
			const DhConfig &config, bytes::const_span random) -> Task<> {
		if (const auto chat = weak.get()) {
			co_await chat->acceptRekeyWith(config, random, generation);
		}
	},
		[=](const QString &error) {
		LOG(
			("SecretChats Error: dhConfig "
				"for rekey in chat %1 failed: %2"
			).arg(
				rawId
			).arg(error));
		if (const auto chat = weak.get()) {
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

Task<> Chat::acceptRekeyWith(
		const DhConfig &config,
		bytes::const_span random,
		uint64 generation) {
	if (generation != _rekeyConfigGeneration) {
		co_return;
	}
	_rekeyConfigRetrySeconds = 0;
	_rekeyConfigPending = false;
	if (_state.state != State::Ready
		|| _state.rekeyState != RekeyState::Accepting) {
		co_return;
	}
	co_await prepareRekey(config, random);
}

Task<> Chat::applyRekeyCommit(int64 exchangeId, uint64 fingerprint) {
	const auto decision = Rekey::CheckCommit(_state, exchangeId, fingerprint);
	if (decision == Rekey::Commit::Ignore) {
		LOG(
			("SecretChats Info: "
			"commitKey for unknown exchange %1 in chat %2, "
			"ignoring."
			).arg(
				exchangeId
			).arg(_state.rawId));
		co_return;
	} else if (decision == Rekey::Commit::Discard) {
		co_await failAndDiscard(u"Key fingerprint mismatch in commitKey."_q);
		co_return;
	}
	LOG(("SecretChats Info: peer committed rekey %1 in chat %2."
		).arg(
			exchangeId
		).arg(_state.rawId));
	adoptRekeyKey();
	co_await maybeSendNoop();
}

Task<> Chat::maybeSendNoop() {
	const auto unsent = ranges::any_of(
		_state.outbox,
		[](const OutboxOp &op) { return !op.sent; });
	if (!unsent) {
		co_await sendServiceAction(
			SecretApi::MTP_decryptedMessageActionNoop());
	}
}

void Chat::clearRekey() {
	resetRekeyConfig();
	Rekey::Clear(_state);
}

void Chat::resetRekeyConfig() {
	afterProtocolCommit([this] {
		_preparedRekey.reset();
		_rekeyConfigPending = false;
		_rekeyConfigRetrySeconds = 0;
		++_rekeyConfigGeneration;
	});
}

} // namespace SecretChats
