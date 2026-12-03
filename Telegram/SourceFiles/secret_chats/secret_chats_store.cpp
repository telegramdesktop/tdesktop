/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "secret_chats/secret_chats_store.h"

#include "base/debug_log.h"
#include "base/openssl_help.h"
#include "secret_chats/secret_chats_encryption.h"
#include "secret_chats/secret_chats_media_tl.h"
#include "storage/details/storage_secret_chat_file.h"
#include "storage/storage_encryption.h"

#include <QtCore/QBuffer>
#include <QtCore/QDataStream>
#include <limits>

namespace SecretChats {
namespace {

constexpr auto kStateVersion = qint32(1);
constexpr auto kStateKeysVersion = qint32(1);
constexpr auto kMaxFilterPins = 64;
constexpr auto kMaxPendingInbound = 32;
constexpr auto kRecordVersion = qint32(1);
constexpr auto kHeadVersion = qint32(1);
constexpr auto kPayloadVersion = qint32(1);
constexpr auto kRecordEnvelopeVersion = qint32(1);
constexpr auto kRecordEnvelopeMagic = qint32(0x53454331); // 'SEC1'
constexpr auto kOutboxOpVersion = qint32(1);
constexpr auto kRecordMacSize = 32;
constexpr auto kMaxPlainSize
	= qint32(std::numeric_limits<qint32>::max() - 64);

enum class StateFlag : qint32 {
	Out = (1 << 0),
	DiscardPending = (1 << 1),
	DiscardWithHistory = (1 << 3),
	InboxReadKnown = (1 << 4),
};

enum class HeadFlag : qint32 {
	Out = (1 << 0),
	TtlChange = (1 << 1),
	Screenshot = (1 << 2),
	HasMedia = (1 << 3),
	Sealed = (1 << 5),
	Unread = (1 << 6),
	FileMissing = (1 << 7),
	SendFailed = (1 << 8),
};

enum class OpFlag : qint32 {
	Service = (1 << 0),
	Sent = (1 << 1),
	WireEncrypted = (1 << 2),
};

enum class RecordFlag : qint32 {
	Out = (1 << 0),
	Unread = (1 << 1),
	TtlChange = (1 << 2),
	Screenshot = (1 << 3),
	SendFailed = (1 << 4),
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

void WipeState(ChatState &state) {
	for (auto &op : state.outbox) {
		WipeAndClear(op.wrapper);
	}
	for (auto &[seq, pending] : state.pendingInbound) {
		WipeAndClear(pending.object);
		WipeAndClear(pending.sealed);
	}
	WipeAndClear(state.key);
	WipeAndClear(state.keyHash);
	WipeAndClear(state.oldKey);
	WipeAndClear(state.rekeyExponent);
	WipeAndClear(state.rekeyGaOrB);
	WipeAndClear(state.rekeyKey);
	WipeAndClear(state.dhPrime);
	WipeAndClear(state.exponent);
	WipeAndClear(state.gaOrB);
}

void WipeRecord(HistoryRecord &record) {
	WipeRecordPayload(record);
	WipeAndClear(record.payloadMac);
}

void WipeRecordPayload(HistoryRecord &record) {
	WipeAndClear(record.text);
	WipeAndClear(record.entitiesTl);
	WipeAndClear(record.mediaTl);
	WipeAndClear(record.viaBotName);
	record.externalStickerVerified = false;
	record.payloadLoaded = false;
}

namespace {

[[nodiscard]] bytes::const_span ConstSpan(const QByteArray &value) {
	return bytes::const_span(
		reinterpret_cast<const bytes::type*>(value.constData()),
		value.size());
}

[[nodiscard]] QByteArray Hmac(
		const QByteArray &key,
		const QByteArray &data) {
	const auto mac = openssl::HmacSha256(ConstSpan(key), ConstSpan(data));
	return QByteArray(
		reinterpret_cast<const char*>(mac.data()),
		mac.size());
}

[[nodiscard]] QByteArray RandomIv() {
	auto random = bytes::vector(Storage::CtrState::kIvSize);
	bytes::set_random(random);
	return QByteArray(
		reinterpret_cast<const char*>(random.data()),
		random.size());
}

} // namespace

QByteArray SealRecordPayload(
		int64 msgId,
		const QByteArray &key,
		const QByteArray &plain) {
	if (plain.size() > kMaxPlainSize) {
		return {};
	}
	if (key.size() != kFileKeySize) {
		return {};
	}
	const auto iv = RandomIv();
	auto padded = QByteArray();
	const auto plainSize = qint32(plain.size());
	padded.reserve(sizeof(plainSize) + plain.size() + 16);
	padded.append(
		reinterpret_cast<const char*>(&plainSize),
		sizeof(plainSize));
	padded.append(plain);
	const auto aligned = ((padded.size() + 15) / 16) * 16;
	padded.append(aligned - padded.size(), '\0');
	auto sealed = padded;
	auto state = Storage::CtrState(ConstSpan(key), ConstSpan(iv));
	state.encrypt(bytes::make_detached_span(sealed), 0);
	auto out = QByteArray();
	out.reserve(8 + iv.size() + sealed.size() + kRecordMacSize);
	out.append(
		reinterpret_cast<const char*>(&kRecordEnvelopeMagic),
		sizeof(kRecordEnvelopeMagic));
	out.append(
		reinterpret_cast<const char*>(&kRecordEnvelopeVersion),
		sizeof(kRecordEnvelopeVersion));
	out.append(iv);
	out.append(sealed);
	WipeAndClear(padded);
	auto macData = QByteArray();
	macData.append(reinterpret_cast<const char*>(&msgId), sizeof(msgId));
	macData.append(out);
	out.append(Hmac(key, macData));
	return out;
}

std::optional<QByteArray> OpenRecordPayload(
		int64 msgId,
		const QByteArray &key,
		const QByteArray &sealedPayload) {
	if (key.size() != kFileKeySize) {
		return std::nullopt;
	}
	const auto headerSize = int(
		sizeof(kRecordEnvelopeMagic)
			+ sizeof(kRecordEnvelopeVersion)
		+ Storage::CtrState::kIvSize);
	if (sealedPayload.size() < headerSize + kRecordMacSize) {
		return std::nullopt;
	}
	auto magic = qint32();
	auto version = qint32();
	memcpy(&magic, sealedPayload.constData(), sizeof(magic));
	memcpy(
		&version,
		sealedPayload.constData() + sizeof(magic),
		sizeof(version));
	if (magic != kRecordEnvelopeMagic
		|| version != kRecordEnvelopeVersion) {
		return std::nullopt;
	}
	const auto body = sealedPayload.left(
		sealedPayload.size() - kRecordMacSize);
	const auto storedMac = sealedPayload.mid(
		sealedPayload.size() - kRecordMacSize);
	auto macData = QByteArray();
	macData.append(reinterpret_cast<const char*>(&msgId), sizeof(msgId));
	macData.append(body);
	if (!Storage::details::EqualBytes(storedMac, Hmac(key, macData))) {
		return std::nullopt;
	}
	const auto iv = body.mid(
		sizeof(magic) + sizeof(version),
		Storage::CtrState::kIvSize);
	auto plain = body.mid(
		sizeof(magic) + sizeof(version) + Storage::CtrState::kIvSize);
	auto state = Storage::CtrState(ConstSpan(key), ConstSpan(iv));
	state.decrypt(bytes::make_detached_span(plain), 0);
	if (plain.size() < int(sizeof(qint32))) {
		WipeAndClear(plain);
		return std::nullopt;
	}
	auto payloadSize = qint32();
	memcpy(&payloadSize, plain.constData(), sizeof(payloadSize));
	if (payloadSize < 0
		|| payloadSize > plain.size() - int(sizeof(payloadSize))) {
		WipeAndClear(plain);
		return std::nullopt;
	}
	auto result = plain.mid(sizeof(payloadSize), payloadSize);
	WipeAndClear(plain);
	return result;
}

bool IsSealedRecordPayload(const QByteArray &payload) {
	if (payload.size() < int(
		sizeof(kRecordEnvelopeMagic) + sizeof(qint32))) {
		return false;
	}
	auto magic = qint32();
	memcpy(&magic, payload.constData(), sizeof(magic));
	return magic == kRecordEnvelopeMagic;
}

void RefreshMediaFlags(HistoryRecord &record) {
	record.hasMedia = !record.mediaTl.isEmpty();
	record.fileMissing = !record.file.valid()
		&& MediaNeedsFile(record.mediaTl);
}

QByteArray SerializeHead(const HistoryRecord &record) {
	auto result = QByteArray();
	{
		auto buffer = QBuffer(&result);
		buffer.open(QIODevice::WriteOnly);
		auto stream = QDataStream(&buffer);
		stream.setVersion(QDataStream::Qt_5_1);
		const auto flags = (record.out ? qint32(HeadFlag::Out) : 0)
			| (record.ttlChange ? qint32(HeadFlag::TtlChange) : 0)
			| (record.screenshot ? qint32(
				HeadFlag::Screenshot) : 0)
			| (record.hasMedia ? qint32(HeadFlag::HasMedia) : 0)
			| (record.sendFailed ? qint32(HeadFlag::SendFailed) : 0)
			| (record.fileMissing ? qint32(
				HeadFlag::FileMissing) : 0)
			| (record.payloadSealed ? qint32(
				HeadFlag::Sealed) : 0)
			| (record.unread ? qint32(HeadFlag::Unread) : 0);
		stream
			<< qint32(kHeadVersion)
			<< qint64(record.msgId)
			<< quint64(record.randomId)
			<< flags
			<< qint32(record.ttl)
			<< qint32(record.destroyAt)
			<< qint32(record.date)
			<< quint64(record.groupedId)
			<< quint64(record.replyToRandomId)
			<< qint64(record.payloadOffset)
			<< qint64(record.payloadSeq)
			<< record.payloadMac;
	}
	return result;
}

std::optional<HistoryRecord> DeserializeHead(const QByteArray &serialized) {
	auto stream = QDataStream(serialized);
	stream.setVersion(QDataStream::Qt_5_1);
	auto version = qint32();
	stream >> version;
	if (stream.status() != QDataStream::Ok || version != kHeadVersion) {
		LOG(("SecretChats Error: could not parse a history head."));
		return std::nullopt;
	}
	auto result = HistoryRecord();
	auto flags = qint32();
	stream
		>> result.msgId
		>> result.randomId
		>> flags
		>> result.ttl
		>> result.destroyAt
		>> result.date
		>> result.groupedId
		>> result.replyToRandomId
		>> result.payloadOffset
		>> result.payloadSeq
		>> result.payloadMac;
	if (stream.status() != QDataStream::Ok
		|| !result.msgId
		|| result.payloadOffset < 0
		|| result.payloadSeq <= 0
		|| result.payloadMac.size() != kRecordMacSize) {
		LOG(("SecretChats Error: could not parse a history head."));
		return std::nullopt;
	}
	result.out = (flags & qint32(HeadFlag::Out)) != 0;
	result.ttlChange = (flags & qint32(HeadFlag::TtlChange)) != 0;
	result.screenshot = (flags & qint32(HeadFlag::Screenshot)) != 0;
	result.hasMedia = (flags & qint32(HeadFlag::HasMedia)) != 0;
	result.sendFailed = (flags & qint32(HeadFlag::SendFailed)) != 0;
	result.fileMissing = (flags & qint32(HeadFlag::FileMissing)) != 0;
	result.payloadSealed = (flags & qint32(HeadFlag::Sealed)) != 0;
	result.unread = (flags & qint32(HeadFlag::Unread)) != 0;
	result.payloadLoaded = false;
	return result;
}

QByteArray SerializePayload(const HistoryRecord &record) {
	auto result = QByteArray();
	{
		auto buffer = QBuffer(&result);
		buffer.open(QIODevice::WriteOnly);
		auto stream = QDataStream(&buffer);
		stream.setVersion(QDataStream::Qt_5_1);
		stream
			<< qint32(kPayloadVersion)
			<< qint64(record.msgId)
			<< record.text
			<< record.mediaTl
			<< quint64(record.file.id)
			<< quint64(record.file.accessHash)
			<< qint64(record.file.size)
			<< qint32(record.file.dcId)
			<< qint32(record.file.fingerprint)
			<< record.entitiesTl
			<< record.viaBotName;
		if (record.externalStickerVerified) {
			stream << true;
		}
	}
	return result;
}

bool ApplyPayload(HistoryRecord &record, const QByteArray &serialized) {
	auto stream = QDataStream(serialized);
	stream.setVersion(QDataStream::Qt_5_1);
	auto version = qint32();
	auto msgId = qint64();
	stream >> version >> msgId;
	if (stream.status() != QDataStream::Ok
		|| version != kPayloadVersion
		|| msgId != record.msgId) {
		return false;
	}
	auto fileId = quint64();
	auto fileAccessHash = quint64();
	auto fileSize = qint64();
	auto fileDcId = qint32();
	auto fileFingerprint = qint32();
	stream
		>> record.text
		>> record.mediaTl
		>> fileId
		>> fileAccessHash
		>> fileSize
		>> fileDcId
		>> fileFingerprint
		>> record.entitiesTl
		>> record.viaBotName;
	record.externalStickerVerified = false;
	if (!stream.atEnd()) {
		stream >> record.externalStickerVerified;
		if (!record.externalStickerVerified || !stream.atEnd()) {
			return false;
		}
	}
	if (stream.status() != QDataStream::Ok) {
		return false;
	}
	record.file = {
		.id = fileId,
		.accessHash = fileAccessHash,
		.size = fileSize,
		.dcId = fileDcId,
		.fingerprint = fileFingerprint,
	};
	RefreshMediaFlags(record);
	record.payloadLoaded = true;
	return true;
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
				: 0)
			| (state.inboxReadKnown
				? qint32(StateFlag::InboxReadKnown)
				: 0);
		stream
			<< qint32(kStateVersion)
			<< qint32(state.rawId)
			<< quint64(state.accessHash)
			<< quint64(state.userId)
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
			<< quint64(state.keysGeneration)
			<< qint64(state.inboxReadTillId)
			<< qint32(state.filterPins.size());
		for (const auto filterId : state.filterPins) {
			stream << qint32(filterId);
		}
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
	if (stream.status() != QDataStream::Ok
		|| count < 0
		|| count > kMaxPendingInbound) {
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
		if (stream.status() != QDataStream::Ok) {
			return std::nullopt;
		}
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
	auto inboxReadTillId = qint64();
	stream >> inboxReadTillId;
	auto filterPins = std::vector<int32>();
	auto filterCount = qint32();
	stream >> filterCount;
	if (filterCount < 0 || filterCount > kMaxFilterPins) {
		return std::nullopt;
	}
	filterPins.reserve(filterCount);
	for (auto i = 0; i != filterCount; ++i) {
		auto filterId = qint32();
		stream >> filterId;
		filterPins.push_back(filterId);
	}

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
	result.userId = userId;
	result.userAccessHash = userAccessHash;
	result.userFirstName = userFirstName;
	result.userLastName = userLastName;
	result.pinned = (pinned != 0);
	result.filterPins = std::move(filterPins);
	result.keysGeneration = keysGeneration;
	result.notifyKnown = (notifyFlags & qint32(NotifyFlag::Known)) != 0;
	if (notifyFlags & qint32(NotifyFlag::HasMuteUntil)) {
		result.notifyMuteUntil = TimeId(notifyMuteUntil);
	}
	if (notifyFlags & qint32(NotifyFlag::HasSound)) {
		result.notifySound = StoredNotifySound{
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
	result.inboxReadKnown = (flags & qint32(
		StateFlag::InboxReadKnown)) != 0;
	result.inboxReadTillId = inboxReadTillId;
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
	result.reserve(128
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
				| (record.sendFailed ? qint32(RecordFlag::SendFailed) : 0)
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
	result.sendFailed = (flags & qint32(RecordFlag::SendFailed)) != 0;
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
	if (op.storedCiphertext) {
		return {};
	}
	auto result = QByteArray();
	{
		auto buffer = QBuffer(&result);
		buffer.open(QIODevice::WriteOnly);
		auto stream = QDataStream(&buffer);
		stream.setVersion(QDataStream::Qt_5_1);
		stream
			<< kOutboxOpVersion
			<< qint32(op.seq)
			<< quint64(op.randomId)
			<< qint64(op.msgId)
			<< ((op.service ? qint32(OpFlag::Service) : 0)
				| (op.sent ? qint32(OpFlag::Sent) : 0)
				| (op.wireEncrypted ? qint32(
					OpFlag::WireEncrypted) : 0))
			<< op.wrapper
			<< qint32(op.file.kind)
			<< quint64(op.file.id)
			<< quint64(op.file.accessHash)
			<< qint32(op.file.parts)
			<< qint32(op.file.fingerprint)
			<< qint32(op.file.big ? 1 : 0)
			<< qint32(op.inSeqNo);
	}
	return result;
}

namespace {

std::optional<OutboxOp> ReadOutboxOp(
		const QByteArray &payload,
		std::optional<int> storedWrapperSize) {
	auto stream = QDataStream(payload);
	stream.setVersion(QDataStream::Qt_5_1);
	auto version = qint32();
	stream >> version;
	if (stream.status() != QDataStream::Ok
		|| version != kOutboxOpVersion) {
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
		>> opFlags;
	if (storedWrapperSize) {
		const auto required = qint32(OpFlag::WireEncrypted);
		auto length = quint32();
		stream >> length;
		if ((opFlags & required) != required
			|| *storedWrapperSize < 0
			|| length != quint32(*storedWrapperSize)) {
			return std::nullopt;
		}
		result.storedCiphertext = true;
	} else {
		stream >> result.wrapper;
	}
	stream >> kind
		>> result.file.id
		>> result.file.accessHash
		>> result.file.parts
		>> result.file.fingerprint
		>> big
		>> result.inSeqNo;
	if (result.inSeqNo < 0 || result.inSeqNo > INT_MAX / 2) {
		WipeAndClear(result.wrapper);
		return std::nullopt;
	}
	if (stream.status() != QDataStream::Ok) {
		LOG(("SecretChats Error: could not parse an outbox op."));
		WipeAndClear(result.wrapper);
		return std::nullopt;
	}
	result.wireEncrypted = (opFlags & qint32(OpFlag::WireEncrypted)) != 0;
	const auto wrapperSize = storedWrapperSize
		? qsizetype(*storedWrapperSize)
		: result.wrapper.size();
	if (result.wireEncrypted
		&& (wrapperSize < kEnvelopeSize + 16
			|| (wrapperSize - kEnvelopeSize) % 16)) {
		WipeAndClear(result.wrapper);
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

} // namespace

std::optional<OutboxOp> DeserializeOutboxOp(const QByteArray &payload) {
	return ReadOutboxOp(payload, std::nullopt);
}

std::optional<OutboxOp> DeserializeOutboxMetadata(
		const QByteArray &payload,
		int storedWrapperSize) {
	return ReadOutboxOp(payload, storedWrapperSize);
}

} // namespace SecretChats
