/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/basic_types.h"
#include "base/flat_map.h"

#include <QtCore/QByteArray>
#include <QtCore/QString>
#include <optional>
#include <vector>

namespace SecretChats {

enum class State : qint32 {
	Requesting = 0,
	Waiting = 1,
	Accepting = 2,
	Ready = 3,
	Closed = 4,
};

enum class RekeyState : qint32 {
	None = 0,
	Requested = 1,
	Accepting = 2,
	Accepted = 3, // Waiting for commitKey or first use.
	Committing = 4, // We sent commitKey but didn't adopt the new key yet.
};

struct EnvelopeFile {
	uint64 id = 0;
	uint64 accessHash = 0;
	int64 size = 0;
	int32 dcId = 0;
	int32 fingerprint = 0;

	[[nodiscard]] bool valid() const {
		return (id != 0) && (dcId != 0) && (size > 0);
	}
};

enum class OutboxFileKind : qint32 {
	None = 0,
	Uploaded = 1,
	Remote = 2,
};

struct OutboxFile {
	OutboxFileKind kind = OutboxFileKind::None;
	uint64 id = 0;
	uint64 accessHash = 0;
	int32 parts = 0;
	int32 fingerprint = 0;
	bool big = false;
	bool operator==(const OutboxFile &) const = default;
};

struct OutboxOp {
	int32 seq = 0;
	uint64 randomId = 0;
	int64 msgId = 0;
	bool service = false;
	bool sent = false;
	QByteArray wrapper;
	OutboxFile file;
	bool wireEncrypted = false;
	bool storedCiphertext = false;
	int32 inSeqNo = 0;
};

struct StoredNotifySound {
	QString title;
	QString data;
	uint64 id = 0;
	bool none = false;

	friend bool operator==(
		const StoredNotifySound &,
		const StoredNotifySound &) = default;
};

struct PendingInbound {
	QByteArray object;
	QByteArray sealed;
	uint64 keyFingerprint = 0;
	TimeId date = 0;
	int32 seq = 0;
	int32 ack = 0;
	int32 version = 2;
	EnvelopeFile file;
};

struct ChatState {
	int32 rawId = 0;
	uint64 accessHash = 0;
	uint64 userId = 0;
	uint64 userAccessHash = 0;
	QString userFirstName;
	QString userLastName;
	State state = State::Requesting;
	bool out = false;
	bool discardPending = false;
	bool discardWithHistory = false;
	TimeId date = 0;
	int32 folderId = 0;
	bool pinned = false;
	std::vector<int32> filterPins;
	int32 myLayer = 0;
	int32 hisLayer = 0;
	int32 ttl = 0;
	int32 inSeqNo = 0;
	int32 outSeqNo = 0;
	int32 hisInSeqNo = 0;

	int32 mtprotoV2Watermark = -1;

	int64 lastMsgId = 0;
	int64 outboxReadTillId = 0;
	int64 inboxReadTillId = 0;
	bool inboxReadKnown = false;
	quint64 keysGeneration = 0;

	bool notifyKnown = false;
	std::optional<TimeId> notifyMuteUntil;
	std::optional<StoredNotifySound> notifySound;

	int32 resendRequestedTill = -1;

	std::vector<OutboxOp> outbox;
	base::flat_map<int32, PendingInbound> pendingInbound;

	QByteArray key;
	uint64 keyFingerprint = 0;
	QByteArray keyHash;

	QByteArray oldKey;
	uint64 oldKeyFingerprint = 0;
	TimeId keyCreatedAt = 0;
	int32 keyOutCount = 0;
	int32 keyInCount = 0;

	RekeyState rekeyState = RekeyState::None;
	int64 rekeyExchangeId = 0;
	QByteArray rekeyExponent;
	QByteArray rekeyGaOrB;
	QByteArray rekeyKey;
	uint64 rekeyKeyFingerprint = 0;

	QByteArray dhPrime;
	int32 dhG = 0;
	int32 dhVersion = 0;
	QByteArray exponent;
	QByteArray gaOrB;
};

struct HistoryRecord {
	int64 msgId = 0;
	uint64 randomId = 0;
	bool out = false;
	bool unread = false;
	bool ttlChange = false;
	bool screenshot = false;
	int32 ttl = 0;
	TimeId destroyAt = 0;
	TimeId date = 0;
	QString text;
	QByteArray entitiesTl;
	QByteArray mediaTl;
	EnvelopeFile file;
	uint64 groupedId = 0;
	uint64 replyToRandomId = 0;
	QString viaBotName;

	int64 payloadOffset = -1;
	int64 payloadSeq = 0;
	QByteArray payloadMac;
	bool payloadLoaded = false;
	bool payloadSealed = false;
	bool payloadUnreadable = false;
	bool externalStickerVerified = false;
	bool hasMedia = false;
	bool fileMissing = false;
	bool sendFailed = false;
};

void WipeState(ChatState &state);
void WipeRecord(HistoryRecord &record);
void WipeRecordPayload(HistoryRecord &record);
void RefreshMediaFlags(HistoryRecord &record);

[[nodiscard]] QByteArray SerializeHead(const HistoryRecord &record);
[[nodiscard]] std::optional<HistoryRecord> DeserializeHead(
	const QByteArray &serialized);
[[nodiscard]] QByteArray SerializePayload(const HistoryRecord &record);
[[nodiscard]] bool ApplyPayload(
	HistoryRecord &record,
	const QByteArray &serialized);

[[nodiscard]] QByteArray SealRecordPayload(
	int64 msgId,
	const QByteArray &key,
	const QByteArray &plain);
[[nodiscard]] std::optional<QByteArray> OpenRecordPayload(
	int64 msgId,
	const QByteArray &key,
	const QByteArray &sealed);
[[nodiscard]] bool IsSealedRecordPayload(const QByteArray &payload);

[[nodiscard]] QByteArray SerializeState(const ChatState &state);
[[nodiscard]] std::optional<ChatState> DeserializeState(
	const QByteArray &serialized);

[[nodiscard]] QByteArray SerializeStateKeys(const ChatState &state);
[[nodiscard]] bool ApplyStateKeys(
	ChatState &state,
	const QByteArray &serialized);

[[nodiscard]] bool HasRequiredKeyMaterial(const ChatState &state);

[[nodiscard]] QByteArray SerializeRecord(const HistoryRecord &record);
[[nodiscard]] std::optional<HistoryRecord> DeserializeRecord(
	const QByteArray &payload);

[[nodiscard]] QByteArray SerializeOutboxOp(const OutboxOp &op);
[[nodiscard]] std::optional<OutboxOp> DeserializeOutboxOp(
	const QByteArray &payload);
[[nodiscard]] std::optional<OutboxOp> DeserializeOutboxMetadata(
	const QByteArray &payload,
	int storedWrapperSize);

} // namespace SecretChats
