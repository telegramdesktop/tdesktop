#pragma once

#include "base/bytes.h"
#include "secret_chats/secret_chats_resend.h"
#include "secret_chats/secret_chats_task.h"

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
		Fn<Task<bool>()> adoptKey;
		Fn<Task<>()> notifyLayer;
		Fn<void()> syncPeer;
		Fn<Task<InboundAdmission>(const QString&)> discard;
		Fn<Task<bool>(
			const PendingInbound&,
			const SecretApi::MTPDdecryptedMessageService&)> earlyResend;
		Fn<Task<bool>(Resend::Range)> requestResend;
		Fn<Task<bool>(ChatState&)> persist;
		Fn<Task<bool>(const PendingInbound&)> apply;
		Fn<Task<>()> maybeRekey;
	};

	Inbound(ChatState &state, Effects effects);

	[[nodiscard]] Task<InboundAdmission> receive(
		const QByteArray &data,
		TimeId date,
		const EnvelopeFile &file,
		std::optional<int32> liveQts = {});
	Task<> drain();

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
	[[nodiscard]] Task<InboundAdmission> handleDecrypted(
		QByteArray object,
		TimeId date,
		int version,
		const EnvelopeFile &file,
		uint64 keyFingerprint,
		bytes::const_span sealed,
		std::optional<int32> liveQts);
	[[nodiscard]] bool decryptPending(PendingInbound &message) const;
	[[nodiscard]] Task<InboundAdmission> process(PendingInbound &&message);
	[[nodiscard]] Task<InboundAdmission> queue(PendingInbound &&message);

	ChatState &_state;
	Effects _effects;

};

} // namespace SecretChats
