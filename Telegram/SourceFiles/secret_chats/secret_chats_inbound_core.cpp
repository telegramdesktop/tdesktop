#include "secret_chats/secret_chats_inbound_core.h"

#include "base/debug_log.h"
#include "secret_chats/secret_chats_encryption.h"
#include "secret_chats/secret_chats_rekey.h"
#include "secret_chats/secret_chats_seq_no.h"
#include "secret_chats/secret_chats_tl_view.h"

namespace SecretChats {
namespace {

constexpr auto kMaxPendingBytes = 1024 * 1024;

struct LayerHeader {
	MTPbytes random;
	MTPint layer;
	MTPint in;
	MTPint out;
};

[[nodiscard]] bool ReadHeader(
		const mtpPrime *&from,
		const mtpPrime *end,
		LayerHeader &header) {
	return from != end
		&& *from++ == SecretApi::mtpc_decryptedMessageLayer
		&& header.random.read(from, end)
		&& header.layer.read(from, end)
		&& header.in.read(from, end)
		&& header.out.read(from, end)
		&& from < end;
}

[[nodiscard]] QByteArray ReadContent(
		const mtpPrime *from,
		const mtpPrime *end) {
	return QByteArray(
		reinterpret_cast<const char*>(from),
		(end - from) * sizeof(mtpPrime));
}

} // namespace

Inbound::Inbound(ChatState &state, Effects effects)
: _state(state)
, _effects(std::move(effects)) {
}

std::optional<SecretApi::MTPDecryptedMessage> Inbound::Parse(
		const PendingInbound &message) {
	const auto primes = PrimesView(message.object);
	auto from = primes.data();
	auto parsed = SecretApi::MTPDecryptedMessage();
	if (!parsed.read(from, primes.data() + primes.size())) {
		return std::nullopt;
	}
	return parsed;
}

std::vector<uint64> Inbound::Advance(
		ChatState &state,
		const PendingInbound &message) {
	state.hisLayer = std::max(state.hisLayer, message.layer);
	auto acknowledged = ApplyInboundSeqNo(state, message);
	Rekey::CountInbound(state, message.keyFingerprint);
	if (auto pending = state.pendingInbound.take(message.seq)) {
		WipeAndClear(pending->object);
		WipeAndClear(pending->sealed);
	}
	return acknowledged;
}

Task<InboundAdmission> Inbound::receive(
		const QByteArray &data,
		TimeId date,
		const EnvelopeFile &file,
		std::optional<int32> liveQts) {
	if (_state.state == State::Closed) {
		co_return InboundAdmission::Accepted;
	} else if (_state.state != State::Ready) {
		co_return InboundAdmission::RetryStorage;
	} else if (data.size() < kEnvelopeSize + 16) {
		LOG(("SecretChats Error: too short envelope in chat %1."
			).arg(_state.rawId));
		co_return InboundAdmission::Accepted;
	}
	auto fingerprint = uint64();
	memcpy(&fingerprint, data.constData(), 8);
	const auto sealed = bytes::make_span(data).subspan(8);
	const auto key = Rekey::InboundKey(_state, fingerprint);
	if (!key) {
		LOG(
			("SecretChats Info: unknown key fingerprint in chat "
				"%1, deferred."
			).arg(_state.rawId));
		co_return InboundAdmission::UnknownKey;
	}
	auto decrypted = tryDecrypt(*key, sealed);
	if (!decrypted) {
		co_return InboundAdmission::Accepted;
	}
	if (key == &_state.rekeyKey) {
		LOG(("SecretChats Info: "
			"peer uses the new key of rekey %1 in chat "
			"%2."
			).arg(
				_state.rekeyExchangeId)
			.arg(_state.rawId));
		if (!co_await _effects.adoptKey()) {
			co_return InboundAdmission::RetryStorage;
		} else if (_state.state != State::Ready) {
			LOG(("SecretChats Info: rekey adoption left chat %1 in state %2."
				).arg(
					_state.rawId)
				.arg(int(_state.state)));
			co_return InboundAdmission::Accepted;
		}
	}
	co_return co_await handleDecrypted(
		std::move(decrypted->object),
		date,
		decrypted->version,
		file,
		fingerprint,
		sealed,
		liveQts);
}

std::optional<Inbound::Decrypted> Inbound::tryDecrypt(
		const QByteArray &key,
		bytes::const_span sealed) const {
	const auto keySpan = bytes::make_span(key);
	const auto v2 = DecryptV2(keySpan, sealed, !_state.out);
	if (v2) {
		return Decrypted{ *v2, 2 };
	}
	const auto triedV1 = (v2.error() == DecryptError::BadMsgKey)
		&& (_state.mtprotoV2Watermark != 0);
	if (triedV1) {
		if (const auto v1 = DecryptV1(keySpan, sealed)) {
			return Decrypted{ *v1, 1 };
		}
	}
	LOG(("SecretChats Error: "
		"could not decrypt a message in chat %1 (v2 error %2%3)."
		).arg(
			_state.rawId)
		.arg(int(v2.error()))
		.arg(triedV1 ? u", v1 tried too"_q : QString()));
	return std::nullopt;
}

Task<InboundAdmission> Inbound::handleDecrypted(
		QByteArray object,
		TimeId date,
		int version,
		const EnvelopeFile &file,
		uint64 keyFingerprint,
		bytes::const_span sealed,
		std::optional<int32> liveQts) {
	const auto wipeObject = gsl::finally([&] { WipeAndClear(object); });
	Expects(object.size() % 4 == 0);

	const auto primes = PrimesView(object);
	const auto end = primes.data() + primes.size();

	if (object.size() >= 4
		&& *primes.data()
			== SecretApi::mtpc_decryptedMessageService8) {
		auto from = primes.data();
		auto bare = SecretApi::MTPDecryptedMessage();
		if (bare.read(from, end, SecretApi::mtpc_decryptedMessageService8)) {
			const auto &fields = bare.c_decryptedMessageService8();
			if (fields.vaction().type()
				!= SecretApi::mtpc_decryptedMessageActionNotifyLayer) {
				LOG(("SecretChats Error: unexpected bare service "
					"action in chat %1.")
					.arg(_state.rawId));
				co_return InboundAdmission::Accepted;
			}
			co_return co_await process({
				.object = std::move(object),
				.keyFingerprint = keyFingerprint,
				.date = date,
				.seq = -1,
				.version = version,
			});
		}
	}

	auto from = primes.data();
	auto header = LayerHeader();
	if (!ReadHeader(from, end, header)) {
		LOG(
			("SecretChats Error: could not parse a message in "
				"chat %1."
			).arg(_state.rawId));
		co_await _effects.notifyLayer();
		co_return InboundAdmission::Accepted;
	}
	const auto randomBytes = header.random.v.size();
	const auto layer = header.layer.v;
	if (randomBytes < 15 || randomBytes > 255) {
		LOG(("SecretChats Error: bad random_bytes size %1 in chat %2."
			).arg(
				randomBytes)
			.arg(_state.rawId));
		co_return InboundAdmission::Accepted;
	} else if (layer < 17) {
		LOG(("SecretChats Error: bad layer %1 in chat %2."
			).arg(
				layer)
			.arg(_state.rawId));
		co_return InboundAdmission::Accepted;
	}

	auto content = from;
	auto parsed = SecretApi::MTPDecryptedMessage();
	const auto known = parsed.read(content, end);
	const auto [status, outRaw, inRaw] = CheckInboundSeqNo(
		_state,
		{ header.in.v, header.out.v },
		version,
		known && Resend::IsPlaceholder(parsed));
	switch (status) {
	case SeqNoStatus::BadParity:
		co_return co_await _effects.discard(u"Bad seq_no parity."_q);
	case SeqNoStatus::Negative:
		co_return co_await _effects.discard(u"Negative seq_no."_q);
	case SeqNoStatus::Old:
		DEBUG_LOG(("SecretChats Info: dropping old seq %1 in chat %2."
			).arg(
				outRaw)
			.arg(_state.rawId));
		co_return InboundAdmission::Accepted;
	case SeqNoStatus::AckDecreased:
		co_return co_await _effects.discard(u"in_seq_no is not monotonic."_q);
	case SeqNoStatus::AckTooHigh:
		co_return co_await _effects.discard(
			u"in_seq_no is bigger than my out count."_q);
	case SeqNoStatus::BelowVersion:
		LOG(
			("SecretChats Error: 1.0 above the 2.0 watermark in "
				"chat %1."
			).arg(_state.rawId));
		co_return InboundAdmission::Accepted;
	case SeqNoStatus::Ready:
	case SeqNoStatus::Gap:
		break;
	}
	if (!known && layer > SecretApi::details::kCurrentLayer) {
		co_await _effects.notifyLayer();
	}

	auto message = PendingInbound{
		.object = ReadContent(from, end),
		.sealed = QByteArray(
			reinterpret_cast<const char*>(sealed.data()),
			sealed.size()),
		.keyFingerprint = keyFingerprint,
		.date = date,
		.seq = outRaw,
		.ack = inRaw,
		.version = version,
		.file = file,
		.layer = layer,
	};
	const auto wipeMessage = gsl::finally([&] {
		WipeAndClear(message.object);
	});
	if (status == SeqNoStatus::Gap) {
		co_return co_await queue(std::move(message));
	}
	message.liveQts = liveQts;
	const auto admission = co_await process(std::move(message));
	if (admission == InboundAdmission::Accepted) {
		co_await drain();
	}
	co_return admission;
}

Task<InboundAdmission> Inbound::queue(PendingInbound &&message) {
	const auto outRaw = message.seq;
	const auto distant = (outRaw - _state.inSeqNo > Resend::kMaxRangeSize);
	auto bytes = message.sealed.size();
	for (const auto &[seq, pending] : _state.pendingInbound) {
		if (seq != outRaw) {
			bytes += pending.sealed.size();
		}
	}
	if (distant || bytes > kMaxPendingBytes) {
		const auto range = Resend::Missing(
			_state,
			distant ? (_state.inSeqNo + 1) : outRaw);
		if (range) {
			if (!co_await _effects.requestResend(*range)) {
				co_return InboundAdmission::RetryStorage;
			}
		}
		co_return InboundAdmission::Defer;
	}
	if (_state.pendingInbound.size() >= kMaxPendingInbound
		&& !_state.pendingInbound.contains(outRaw)) {
		LOG(("SecretChats Info: pending queue full in chat %1, "
			"deferring %2."
			).arg(
				_state.rawId)
			.arg(outRaw));
		co_return InboundAdmission::Defer;
	}
	LOG(("SecretChats Info: gap %1..%2 in chat %3, queued."
		).arg(
			_state.inSeqNo)
		.arg(outRaw)
		.arg(_state.rawId));
	if (const auto early = Resend::EarlyRequest(message)) {
		if (!co_await _effects.earlyResend(
				message,
				early->c_decryptedMessageService())) {
			co_return InboundAdmission::RetryStorage;
		}
	}
	if (_state.state == State::Closed) {
		co_return InboundAdmission::Accepted;
	}
	const auto range = Resend::Missing(_state, outRaw);
	if (range) {
		if (!co_await _effects.requestResend(*range)) {
			co_return InboundAdmission::RetryStorage;
		}
	}
	auto state = _state;
	const auto wipe = gsl::finally([&] { WipeState(state); });
	if (range) {
		state.resendRequestedTill = range->last;
	}
	state.hisLayer = std::max(state.hisLayer, message.layer);
	WipeAndClear(message.object);
	auto &slot = state.pendingInbound[outRaw];
	WipeAndClear(slot.object);
	WipeAndClear(slot.sealed);
	slot = std::move(message);
	if (!co_await _effects.persist(state)) {
		LOG(("SecretChats Error: gap envelope persistence "
			"refused."));
		co_return InboundAdmission::RetryStorage;
	}
	std::swap(_state, state);
	if (_state.hisLayer > state.hisLayer) {
		_effects.syncPeer();
	}
	co_return InboundAdmission::Accepted;
}

Task<> Inbound::drain() {
	while (!_state.pendingInbound.empty()
		&& _state.pendingInbound.begin()->first < _state.inSeqNo) {
		const auto i = _state.pendingInbound.begin();
		WipeAndClear(i->second.object);
		WipeAndClear(i->second.sealed);
		_state.pendingInbound.erase(i);
	}
	while (!_state.pendingInbound.empty()
		&& _state.pendingInbound.begin()->first == _state.inSeqNo) {
		auto i = _state.pendingInbound.begin();
		auto next = i->second;
		if (!decryptPending(next)) {
			LOG(("SecretChats Error: could not decrypt queued "
				"message %1 in chat %2.")
				.arg(i->first)
				.arg(_state.rawId));
			co_return;
		}
		const auto seq = i->first;
		next.ack = std::max(next.ack, _state.hisInSeqNo);
		const auto admitted = co_await process(std::move(next));
		if (admitted != InboundAdmission::Accepted || _state.inSeqNo <= seq) {
			co_return;
		}
	}
}

bool Inbound::decryptPending(PendingInbound &message) const {
	if (message.object.isEmpty() && !message.sealed.isEmpty()) {
		const auto key = Rekey::InboundKey(_state, message.keyFingerprint);
		if (!key) {
			return false;
		}
		auto decrypted = tryDecrypt(*key, bytes::make_span(message.sealed));
		if (!decrypted) {
			return false;
		}
		const auto wipeDecrypted = gsl::finally([&] {
			WipeAndClear(decrypted->object);
		});
		const auto primes = PrimesView(decrypted->object);
		auto from = primes.data();
		const auto end = from + primes.size();
		auto header = LayerHeader();
		if (decrypted->object.size() % sizeof(mtpPrime)
			|| !ReadHeader(from, end, header)) {
			LOG(("SecretChats Error: could not parse a queued "
				"layer in "
				"chat %1.")
				.arg(_state.rawId));
			return false;
		}
		message.object = ReadContent(from, end);
		message.version = decrypted->version;
	}
	return !message.object.isEmpty();
}

Task<InboundAdmission> Inbound::process(PendingInbound &&message) {
	const auto wipeInbound = gsl::finally([&] {
		WipeAndClear(message.object);
	});
	if (!decryptPending(message)) {
		LOG(
			("SecretChats Error: could not decrypt a queued "
				"message in "
			"chat %1.")
				.arg(_state.rawId));
		co_return InboundAdmission::Accepted;
	}
	if (message.seq >= 0) {
		Assert(message.seq == _state.inSeqNo);
		if (message.ack < _state.hisInSeqNo) {
			co_return co_await _effects.discard(
				u"in_seq_no decreased along the stream."_q);
		}
	}
	const auto layer = _state.hisLayer;
	if (!co_await _effects.apply(message)) {
		LOG(
			("SecretChats Error: not accepting a message in chat "
				"%1: its "
			"record did not reach the disk.")
				.arg(_state.rawId));
		co_return InboundAdmission::RetryStorage;
	}
	if (_state.hisLayer > layer) {
		_effects.syncPeer();
	}
	co_await _effects.maybeRekey();
	co_return InboundAdmission::Accepted;
}

} // namespace SecretChats
