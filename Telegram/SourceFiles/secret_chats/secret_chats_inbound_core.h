#pragma once

#include "base/bytes.h"
#include "secret_chats/secret_chats_resend.h"

namespace SecretChats {

enum class InboundAdmission {
	Accepted,
	Defer,
	UnknownKey,
	RetryStorage,
};

class Inbound final {
public:
	struct Effects {
		Fn<bool()> adoptKey;
		Fn<void()> notifyLayer;
		Fn<void()> syncPeer;
		Fn<InboundAdmission(const QString&)> discard;
		Fn<bool(
			const PendingInbound&,
			const SecretApi::MTPDdecryptedMessageService&)> earlyResend;
		Fn<bool(Resend::Range)> requestResend;
		Fn<bool()> persist;
		Fn<bool(const PendingInbound&)> apply;
		Fn<void()> maybeRekey;
	};

	Inbound(ChatState &state, Effects effects);

	[[nodiscard]] InboundAdmission receive(
		const QByteArray &data,
		TimeId date,
		const EnvelopeFile &file,
		std::optional<int32> liveQts = {});
	void drain();

	[[nodiscard]] static std::optional<SecretApi::MTPDecryptedMessage> Parse(
		const PendingInbound &message);
	[[nodiscard]] static std::vector<uint64> Advance(
		ChatState &state,
		const PendingInbound &message);

private:
	struct Decrypted {
		QByteArray object;
		int version = 2;
	};

	[[nodiscard]] std::optional<Decrypted> tryDecrypt(
		const QByteArray &key,
		bytes::const_span sealed) const;
	[[nodiscard]] InboundAdmission handleDecrypted(
		QByteArray object,
		TimeId date,
		int version,
		const EnvelopeFile &file,
		uint64 keyFingerprint,
		bytes::const_span sealed,
		std::optional<int32> liveQts);
	[[nodiscard]] bool decryptPending(PendingInbound &message) const;
	[[nodiscard]] InboundAdmission process(PendingInbound &&message);
	[[nodiscard]] InboundAdmission queue(PendingInbound &&message);

	ChatState &_state;
	Effects _effects;

};

} // namespace SecretChats
