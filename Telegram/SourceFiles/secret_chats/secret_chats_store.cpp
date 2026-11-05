/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "secret_chats/secret_chats_store.h"

#include "secret_chats/secret_chats_encryption.h"

#include <QtCore/QBuffer>
#include <QtCore/QDataStream>

namespace SecretChats {
namespace {

constexpr auto kStateVersion = qint32(1);
constexpr auto kStateKeysVersion = qint32(1);
constexpr auto kRecordVersion = qint32(1);
constexpr auto kOutboxOpVersion = qint32(1);

enum class StateFlag : qint32 {
	Out = (1 << 0),
	DiscardPending = (1 << 1),
	DiscardWithHistory = (1 << 3),
};

enum class OpFlag : qint32 {
	Service = (1 << 0),
	Sent = (1 << 1),
};

enum class RecordFlag : qint32 {
	Out = (1 << 0),
	Unread = (1 << 1),
	TtlChange = (1 << 2),
	Screenshot = (1 << 3),
};

enum class NotifyFlag : qint32 {
	Known = (1 << 0),
	HasMuteUntil = (1 << 1),
	HasSound = (1 << 2),
	SoundNone = (1 << 3),
};

[[nodiscard]] bool ValidStateValue(qint32 value) {
	switch (State(value)) {
	case State::Requesting:
	case State::Waiting:
	case State::Accepting:
	case State::Ready:
	case State::Closed:
		return true;
	}
	return false;
}

[[nodiscard]] bool ValidRekeyStateValue(qint32 value) {
	switch (RekeyState(value)) {
	case RekeyState::None:
	case RekeyState::Requested:
	case RekeyState::Accepting:
	case RekeyState::Accepted:
	case RekeyState::Committing:
		return true;
	}
	return false;
}

[[nodiscard]] RekeyState NormalizedRekeyState(
		RekeyState state,
		const ChatState &fields) {
	const auto broken = [&] {
		switch (state) {
		case RekeyState::None:
			return false;
		case RekeyState::Requested:
			return (fields.rekeyExponent.size() != kKeySize)
				|| fields.rekeyGaOrB.isEmpty();
		case RekeyState::Accepting:
			return fields.rekeyGaOrB.isEmpty();
		case RekeyState::Accepted:
		case RekeyState::Committing:
			return (fields.rekeyKey.size() != kKeySize);
		}
		Unexpected("State in NormalizedRekeyState.");
	}();
	if (broken) {
		LOG(("SecretChats Error: chat %1 rekey state %2 had no data, "
			"reset."
			).arg(
				fields.rawId
			).arg(int(state)));
		return RekeyState::None;
	}
	return state;
}

} // namespace

void WipeRecord(HistoryRecord &record) {
	WipeAndClear(record.text);
	WipeAndClear(record.entitiesTl);
	WipeAndClear(record.mediaTl);
	WipeAndClear(record.viaBotName);
}

QByteArray SerializeState(const ChatState &state) {
	auto result = QByteArray();
	{
		auto buffer = QBuffer(&result);
		buffer.open(QIODevice::WriteOnly);
		auto stream = QDataStream(&buffer);
		stream.setVersion(QDataStream::Qt_5_1);
		const auto flags = (state.out ? qint32(StateFlag::Out) : 0)
			| (state.discardPending ? qint32(
				StateFlag::DiscardPending) : 0)
			| (state.discardWithHistory
				? qint32(StateFlag::DiscardWithHistory)
				: 0);
		stream
			<< qint32(kStateVersion)
			<< qint32(state.rawId)
			<< quint64(state.accessHash)
			<< quint64(state.userId.bare)
			<< quint64(state.userAccessHash)
			<< qint32(state.state)
			<< flags
			<< qint32(state.date)
			<< qint32(state.folderId)
			<< qint32(state.myLayer)
			<< qint32(state.hisLayer)
			<< qint32(state.ttl)
			<< qint32(state.inSeqNo)
			<< qint32(state.outSeqNo)
			<< qint32(state.hisInSeqNo)
			<< qint32(state.mtprotoV2Watermark)
			<< qint64(state.lastMsgId)
			<< qint32(state.resendRequestedTill)
			<< qint32(state.pendingInbound.size());
		for (const auto &[seq, pending] : state.pendingInbound) {
			stream
				<< qint32(pending.seq)
				<< qint32(pending.ack)
				<< qint32(pending.version)
				<< qint32(pending.date)
				<< pending.object
				<< quint64(pending.file.id)
				<< quint64(pending.file.accessHash)
				<< qint64(pending.file.size)
				<< qint32(pending.file.dcId)
				<< qint32(pending.file.fingerprint)
				<< pending.sealed
				<< quint64(pending.keyFingerprint);
		}
		stream
			<< qint32(state.keyCreatedAt)
			<< qint32(state.keyOutCount)
			<< qint32(state.keyInCount)
			<< qint32(state.rekeyState)
			<< qint64(state.rekeyExchangeId)
			<< qint64(state.outboxReadTillId);
		stream
			<< state.userFirstName
			<< state.userLastName;
		const auto &sound = state.notifySound;
		const auto notifyFlags = (state.notifyKnown
				? qint32(NotifyFlag::Known)
				: 0)
			| (state.notifyMuteUntil ? qint32(
				NotifyFlag::HasMuteUntil) : 0)
			| (sound ? qint32(NotifyFlag::HasSound) : 0)
			| ((sound && sound->none) ? qint32(
				NotifyFlag::SoundNone) : 0);
		stream
			<< notifyFlags
			<< qint32(state.notifyMuteUntil.value_or(0))
			<< quint64(sound ? sound->id : 0)
			<< (sound ? sound->title : QString())
			<< (sound ? sound->data : QString());
		stream
			<< qint32(state.pinned ? 1 : 0)
			<< quint64(state.keysGeneration);
	}
	return result;
}

std::optional<ChatState> DeserializeState(const QByteArray &serialized) {
	auto stream = QDataStream(serialized);
	stream.setVersion(QDataStream::Qt_5_1);

	auto version = qint32();
	stream >> version;
	if (stream.status() != QDataStream::Ok
		|| version != kStateVersion) {
		return std::nullopt;
	}
	auto rawId = qint32();
	auto accessHash = quint64();
	auto userId = quint64();
	auto userAccessHash = quint64();
	auto stateValue = qint32();
	auto flags = qint32();
	auto date = qint32();
	auto folderId = qint32();
	auto myLayer = qint32();
	auto hisLayer = qint32();
	auto ttl = qint32();
	auto inSeqNo = qint32();
	auto outSeqNo = qint32();
	auto hisInSeqNo = qint32();
	auto mtprotoV2Watermark = qint32();
	auto lastMsgId = qint64();
	auto resendRequestedTill = qint32();
	stream
		>> rawId
		>> accessHash
		>> userId
		>> userAccessHash
		>> stateValue
		>> flags
		>> date
		>> folderId
		>> myLayer
		>> hisLayer
		>> ttl
		>> inSeqNo
		>> outSeqNo
		>> hisInSeqNo
		>> mtprotoV2Watermark
		>> lastMsgId
		>> resendRequestedTill;

	auto pendingInbound = base::flat_map<int32, PendingInbound>();
	auto count = qint32();
	stream >> count;
	if (stream.status() != QDataStream::Ok || count < 0) {
		return std::nullopt;
	}
	for (auto i = qint32(0); i != count; ++i) {
		auto pending = PendingInbound();
		auto pendingDate = qint32();
		stream
			>> pending.seq
			>> pending.ack
			>> pending.version
			>> pendingDate
			>> pending.object;
		pending.date = pendingDate;
		auto fileId = quint64();
		auto fileAccessHash = quint64();
		auto fileSize = qint64();
		auto fileDcId = qint32();
		auto fileFingerprint = qint32();
		stream
			>> fileId
			>> fileAccessHash
			>> fileSize
			>> fileDcId
			>> fileFingerprint;
		pending.file = {
			.id = fileId,
			.accessHash = fileAccessHash,
			.size = fileSize,
			.dcId = fileDcId,
			.fingerprint = fileFingerprint,
		};
		stream >> pending.sealed >> pending.keyFingerprint;
		pendingInbound.emplace(pending.seq, std::move(pending));
	}

	auto keyCreatedAt = qint32();
	auto keyOutCount = qint32();
	auto keyInCount = qint32();
	auto rekeyState = qint32();
	auto rekeyExchangeId = qint64();
	auto outboxReadTillId = qint64();
	stream
		>> keyCreatedAt
		>> keyOutCount
		>> keyInCount
		>> rekeyState
		>> rekeyExchangeId
		>> outboxReadTillId;

	auto userFirstName = QString();
	auto userLastName = QString();
	stream >> userFirstName >> userLastName;

	auto notifyFlags = qint32();
	auto notifyMuteUntil = qint32();
	auto notifySoundId = quint64();
	auto notifySoundTitle = QString();
	auto notifySoundData = QString();
	stream
		>> notifyFlags
		>> notifyMuteUntil
		>> notifySoundId
		>> notifySoundTitle
		>> notifySoundData;

	auto pinned = qint32();
	stream >> pinned;
	auto keysGeneration = quint64();
	stream >> keysGeneration;

	if (stream.status() != QDataStream::Ok
		|| !rawId
		|| !userId
		|| !ValidStateValue(stateValue)
		|| !ValidRekeyStateValue(rekeyState)) {
		return std::nullopt;
	}
	auto result = ChatState();
	result.rawId = rawId;
	result.accessHash = accessHash;
	result.userId = UserId(BareId(userId));
	result.userAccessHash = userAccessHash;
	result.userFirstName = userFirstName;
	result.userLastName = userLastName;
	result.pinned = (pinned != 0);
	result.keysGeneration = keysGeneration;
	result.notifyKnown = (notifyFlags & qint32(NotifyFlag::Known)) != 0;
	if (notifyFlags & qint32(NotifyFlag::HasMuteUntil)) {
		result.notifyMuteUntil = TimeId(notifyMuteUntil);
	}
	if (notifyFlags & qint32(NotifyFlag::HasSound)) {
		result.notifySound = Data::NotifySound{
			.title = notifySoundTitle,
			.data = notifySoundData,
			.id = notifySoundId,
			.none = (notifyFlags & qint32(
				NotifyFlag::SoundNone)) != 0,
		};
	}
	result.state = State(stateValue);
	result.out = (flags & qint32(StateFlag::Out)) != 0;
	result.discardPending = (flags & qint32(
		StateFlag::DiscardPending)) != 0;
	result.discardWithHistory
		= (flags & qint32(StateFlag::DiscardWithHistory)) != 0;
	result.date = date;
	result.folderId = folderId;
	result.myLayer = myLayer;
	result.hisLayer = hisLayer;
	result.ttl = ttl;
	result.inSeqNo = inSeqNo;
	result.outSeqNo = outSeqNo;
	result.hisInSeqNo = hisInSeqNo;
	result.mtprotoV2Watermark = mtprotoV2Watermark;
	result.lastMsgId = lastMsgId;
	result.outboxReadTillId = outboxReadTillId;
	result.resendRequestedTill = resendRequestedTill;
	result.pendingInbound = std::move(pendingInbound);
	result.keyCreatedAt = keyCreatedAt;
	result.keyOutCount = keyOutCount;
	result.keyInCount = keyInCount;
	result.rekeyState = RekeyState(rekeyState);
	result.rekeyExchangeId = rekeyExchangeId;
	return result;
}

QByteArray SerializeStateKeys(const ChatState &state) {
	auto result = QByteArray();
	result.reserve(64
		+ state.key.size()
		+ state.keyHash.size()
		+ state.dhPrime.size()
		+ state.exponent.size()
		+ state.gaOrB.size()
		+ state.oldKey.size()
		+ state.rekeyExponent.size()
		+ state.rekeyGaOrB.size()
		+ state.rekeyKey.size());
	{
		auto buffer = QBuffer(&result);
		buffer.open(QIODevice::WriteOnly);
		auto stream = QDataStream(&buffer);
		stream.setVersion(QDataStream::Qt_5_1);
		stream
			<< qint32(kStateKeysVersion)
			<< state.key
			<< quint64(state.keyFingerprint)
			<< state.keyHash
			<< state.dhPrime
			<< qint32(state.dhG)
			<< qint32(state.dhVersion)
			<< state.exponent
			<< state.gaOrB
			<< state.oldKey
			<< quint64(state.oldKeyFingerprint)
			<< state.rekeyExponent
			<< state.rekeyGaOrB
			<< state.rekeyKey
			<< quint64(state.rekeyKeyFingerprint);
	}
	return result;
}

bool ApplyStateKeys(ChatState &state, const QByteArray &serialized) {
	if (serialized.isEmpty()) {
		state.rekeyState = NormalizedRekeyState(
			state.rekeyState,
			state);
		return true;
	}
	auto stream = QDataStream(serialized);
	stream.setVersion(QDataStream::Qt_5_1);
	auto version = qint32();
	stream >> version;
	if (stream.status() != QDataStream::Ok
		|| version != kStateKeysVersion) {
		return false;
	}
	auto key = QByteArray();
	auto keyFingerprint = quint64();
	auto keyHash = QByteArray();
	auto dhPrime = QByteArray();
	auto dhG = qint32();
	auto dhVersion = qint32();
	auto exponent = QByteArray();
	auto gaOrB = QByteArray();
	auto oldKey = QByteArray();
	auto oldKeyFingerprint = quint64();
	auto rekeyExponent = QByteArray();
	auto rekeyGaOrB = QByteArray();
	auto rekeyKey = QByteArray();
	auto rekeyKeyFingerprint = quint64();
	stream
		>> key
		>> keyFingerprint
		>> keyHash
		>> dhPrime
		>> dhG
		>> dhVersion
		>> exponent
		>> gaOrB
		>> oldKey
		>> oldKeyFingerprint
		>> rekeyExponent
		>> rekeyGaOrB
		>> rekeyKey
		>> rekeyKeyFingerprint;
	if (stream.status() != QDataStream::Ok
		|| (!key.isEmpty() && key.size() != kKeySize)
		|| (!keyHash.isEmpty() && keyHash.size() != kKeyHashSize)
		|| (!exponent.isEmpty() && exponent.size() != kKeySize)
		|| (!oldKey.isEmpty() && oldKey.size() != kKeySize)
		|| (!rekeyExponent.isEmpty()
			&& rekeyExponent.size() != kKeySize)
		|| (!rekeyKey.isEmpty() && rekeyKey.size() != kKeySize)) {
		return false;
	}
	state.key = key;
	state.keyFingerprint = keyFingerprint;
	state.keyHash = keyHash;
	state.dhPrime = dhPrime;
	state.dhG = dhG;
	state.dhVersion = dhVersion;
	state.exponent = exponent;
	state.gaOrB = gaOrB;
	state.oldKey = oldKey;
	state.oldKeyFingerprint = oldKeyFingerprint;
	state.rekeyExponent = rekeyExponent;
	state.rekeyGaOrB = rekeyGaOrB;
	state.rekeyKey = rekeyKey;
	state.rekeyKeyFingerprint = rekeyKeyFingerprint;
	state.rekeyState = NormalizedRekeyState(state.rekeyState, state);
	return true;
}

bool HasRequiredKeyMaterial(const ChatState &state) {
	switch (state.state) {
	case State::Requesting:
	case State::Waiting:
		return !state.exponent.isEmpty()
			&& !state.gaOrB.isEmpty()
			&& !state.dhPrime.isEmpty();
	case State::Accepting:
		return !state.key.isEmpty() && !state.gaOrB.isEmpty();
	case State::Ready:
		return !state.key.isEmpty();
	case State::Closed:
		return true;
	}
	Unexpected("State in HasRequiredKeyMaterial.");
}

QByteArray SerializeRecord(const HistoryRecord &record) {
	auto result = QByteArray();
	{
		auto buffer = QBuffer(&result);
		buffer.open(QIODevice::WriteOnly);
		auto stream = QDataStream(&buffer);
		stream.setVersion(QDataStream::Qt_5_1);
		stream
			<< qint32(kRecordVersion)
			<< qint64(record.msgId)
			<< quint64(record.randomId)
			<< ((record.out ? qint32(RecordFlag::Out) : 0)
				| (record.unread ? qint32(
					RecordFlag::Unread) : 0)
				| (record.ttlChange ? qint32(
					RecordFlag::TtlChange) : 0)
				| (record.screenshot ? qint32(
					RecordFlag::Screenshot) : 0))
			<< qint32(record.ttl)
			<< qint32(record.destroyAt)
			<< qint32(record.date)
			<< record.text
			<< record.mediaTl
			<< quint64(record.file.id)
			<< quint64(record.file.accessHash)
			<< qint64(record.file.size)
			<< qint32(record.file.dcId)
			<< qint32(record.file.fingerprint)
			<< quint64(record.groupedId)
			<< quint64(record.replyToRandomId)
			<< record.entitiesTl
			<< record.viaBotName;
	}
	return result;
}

std::optional<HistoryRecord> DeserializeRecord(const QByteArray &payload) {
	auto stream = QDataStream(payload);
	stream.setVersion(QDataStream::Qt_5_1);
	auto version = qint32();
	stream >> version;
	if (stream.status() != QDataStream::Ok
		|| version < 1
		|| version > kRecordVersion) {
		LOG(("SecretChats Error: could not parse a history record."));
		return std::nullopt;
	}
	auto result = HistoryRecord();
	auto flags = qint32();
	auto fileId = quint64();
	auto fileAccessHash = quint64();
	auto fileSize = qint64();
	auto fileDcId = qint32();
	auto fileFingerprint = qint32();
	stream
		>> result.msgId
		>> result.randomId
		>> flags
		>> result.ttl
		>> result.destroyAt
		>> result.date
		>> result.text
		>> result.mediaTl
		>> fileId
		>> fileAccessHash
		>> fileSize
		>> fileDcId
		>> fileFingerprint
		>> result.groupedId
		>> result.replyToRandomId
		>> result.entitiesTl
		>> result.viaBotName;
	if (stream.status() != QDataStream::Ok) {
		LOG(("SecretChats Error: could not parse a history record."));
		return std::nullopt;
	}
	result.out = (flags & qint32(RecordFlag::Out)) != 0;
	result.unread = (flags & qint32(RecordFlag::Unread)) != 0;
	result.ttlChange = (flags & qint32(RecordFlag::TtlChange)) != 0;
	result.screenshot = (flags & qint32(RecordFlag::Screenshot)) != 0;
	result.file = {
		.id = fileId,
		.accessHash = fileAccessHash,
		.size = fileSize,
		.dcId = fileDcId,
		.fingerprint = fileFingerprint,
	};
	return result;
}

QByteArray SerializeOutboxOp(const OutboxOp &op) {
	auto result = QByteArray();
	{
		auto buffer = QBuffer(&result);
		buffer.open(QIODevice::WriteOnly);
		auto stream = QDataStream(&buffer);
		stream.setVersion(QDataStream::Qt_5_1);
		stream
			<< qint32(kOutboxOpVersion)
			<< qint32(op.seq)
			<< quint64(op.randomId)
			<< qint64(op.msgId)
			<< ((op.service ? qint32(OpFlag::Service) : 0)
				| (op.sent ? qint32(OpFlag::Sent) : 0))
			<< op.wrapper
			<< qint32(op.file.kind)
			<< quint64(op.file.id)
			<< quint64(op.file.accessHash)
			<< qint32(op.file.parts)
			<< qint32(op.file.fingerprint)
			<< qint32(op.file.big ? 1 : 0);
	}
	return result;
}

std::optional<OutboxOp> DeserializeOutboxOp(const QByteArray &payload) {
	auto stream = QDataStream(payload);
	stream.setVersion(QDataStream::Qt_5_1);
	auto version = qint32();
	stream >> version;
	if (stream.status() != QDataStream::Ok
		|| version < 1
		|| version > kOutboxOpVersion) {
		LOG(("SecretChats Error: could not parse an outbox op."));
		return std::nullopt;
	}
	auto result = OutboxOp();
	auto opFlags = qint32();
	auto kind = qint32();
	auto big = qint32();
	stream
		>> result.seq
		>> result.randomId
		>> result.msgId
		>> opFlags
		>> result.wrapper
		>> kind
		>> result.file.id
		>> result.file.accessHash
		>> result.file.parts
		>> result.file.fingerprint
		>> big;
	if (stream.status() != QDataStream::Ok) {
		LOG(("SecretChats Error: could not parse an outbox op."));
		return std::nullopt;
	}
	result.service = (opFlags & qint32(OpFlag::Service)) != 0;
	result.sent = (opFlags & qint32(OpFlag::Sent)) != 0;
	result.file.kind = (kind >= 0
		&& kind <= qint32(
		OutboxFileKind::Remote))
		? OutboxFileKind(kind)
		: OutboxFileKind::None;
	result.file.big = (big != 0);
	return result;
}

} // namespace SecretChats
