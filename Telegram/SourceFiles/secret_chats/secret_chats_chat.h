/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "secret_chats/secret_chats_store.h"
#include "secret_scheme.h"

class History;
class HistoryItem;
class UserData;
class SecretChatData;
struct TextWithEntities;

namespace Main {
class Session;
} // namespace Main

namespace MTP {
class Error;
} // namespace MTP

namespace SecretChats {

class Instance;

class Chat final {
public:
	Chat(not_null<Instance*> owner, ChatState &&state);
	~Chat();

	[[nodiscard]] SecretChatId id() const {
		return _state.id();
	}
	[[nodiscard]] int32 rawId() const {
		return _state.rawId;
	}
	[[nodiscard]] const ChatState &state() const {
		return _state;
	}
	[[nodiscard]] not_null<SecretChatData*> peer() const {
		return _peer;
	}
	[[nodiscard]] not_null<UserData*> user() const;

	void resume();

	void sendRequest();
	void sendAccept();
	void apply(const MTPEncryptedChat &chat);
	void discard(bool deleteHistory);

	void sendText(const TextWithEntities &text);

	void handleEncrypted(const QByteArray &data, TimeId date);

private:
	[[nodiscard]] Main::Session &session() const;
	[[nodiscard]] not_null<History*> history() const;

	[[nodiscard]] int xIn() const {
		return _state.out ? 0 : 1;
	}
	[[nodiscard]] MTPInputEncryptedChat inputChat() const;
	[[nodiscard]] uint64 allocateRandomId() const;

	void applyWaiting(const MTPDencryptedChatWaiting &data);
	void applyReady(const MTPDencryptedChat &data);
	void applyDiscarded(const MTPDencryptedChatDiscarded &data);
	void becomeReady();
	void markClosed();
	void failAndDiscard(const QString &reason);
	void sendDiscard();
	void checkStillExists();
	void clearHandshake();
	void persist();
	void syncPeer();
	void materializeHistory();

	void sendNotifyLayer();

	void enqueueAndSend(OutboxOp &&op);
	void sendOp(const OutboxOp &op);
	void resendUnsent();
	void applySent(uint64 randomId, TimeId date);
	void failSent(uint64 randomId, const MTP::Error &error);
	[[nodiscard]] OutboxOp *opByRandomId(uint64 randomId);
	[[nodiscard]] HistoryItem *outboxItem(const OutboxOp &op) const;
	void wipeOutbox();

	struct InboundMessage {
		QByteArray object;
		TimeId date = 0;
		int32 seq = 0;
		int32 ack = 0;
		int version = 2;
	};

	void processParked();
	void handleDecrypted(
		const QByteArray &object,
		TimeId date,
		int version);
	void processInbound(InboundMessage &&message);
	void applyInbound(const InboundMessage &message);
	void applyInboundText(
		const InboundMessage &message,
		uint64 randomId,
		const QString &text);
	void applyInboundAction(
		const InboundMessage &message,
		uint64 randomId,
		const SecretApi::MTPDecryptedMessageAction &action);
	void ackHisInSeqNo(int32 hisInSeqNo);
	void requestResend(int32 fromRaw, int32 tillRaw);
	void serveResend(int32 startWire, int32 endWire);
	void maybeServeEarlyResend(const InboundMessage &message);

	const not_null<Instance*> _owner;
	ChatState _state;
	SecretChatData *_peer = nullptr;
	mtpRequestId _requestId = 0;

	base::flat_map<uint64, int> _sendRetries;

	std::vector<std::pair<QByteArray, TimeId>> _parkedEnvelopes;

	base::flat_map<int32, InboundMessage> _pendingInbound;

	base::flat_set<uint64> _seenRandomIds;

	int32 _resendRequestedTill = -1;

};

} // namespace SecretChats
