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

enum class StateFlag : qint32 {
	Out = (1 << 0),
	DiscardPending = (1 << 1),
	MtprotoV2Seen = (1 << 2),
	DiscardWithHistory = (1 << 3),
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

} // namespace

QByteArray SerializeState(const ChatState &state) {
	auto result = QByteArray();
	result.reserve(128
		+ state.key.size()
		+ state.keyHash.size()
		+ state.dhPrime.size()
		+ state.exponent.size()
		+ state.gaOrB.size());
	{
		auto buffer = QBuffer(&result);
		buffer.open(QIODevice::WriteOnly);
		auto stream = QDataStream(&buffer);
		stream.setVersion(QDataStream::Qt_5_1);
		const auto flags = (state.out ? qint32(StateFlag::Out) : 0)
			| (state.discardPending ? qint32(
				StateFlag::DiscardPending) : 0)
			| (state.mtprotoV2Seen ? qint32(
				StateFlag::MtprotoV2Seen) : 0)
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
			<< state.key
			<< quint64(state.keyFingerprint)
			<< state.keyHash
			<< state.dhPrime
			<< qint32(state.dhG)
			<< qint32(state.dhVersion)
			<< state.exponent
			<< state.gaOrB;
	}
	return result;
}

std::optional<ChatState> DeserializeState(const QByteArray &serialized) {
	auto stream = QDataStream(serialized);
	stream.setVersion(QDataStream::Qt_5_1);

	auto version = qint32();
	stream >> version;
	if (stream.status() != QDataStream::Ok || version != kStateVersion) {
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
	auto key = QByteArray();
	auto keyFingerprint = quint64();
	auto keyHash = QByteArray();
	auto dhPrime = QByteArray();
	auto dhG = qint32();
	auto dhVersion = qint32();
	auto exponent = QByteArray();
	auto gaOrB = QByteArray();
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
		>> key
		>> keyFingerprint
		>> keyHash
		>> dhPrime
		>> dhG
		>> dhVersion
		>> exponent
		>> gaOrB;
	if (stream.status() != QDataStream::Ok
		|| !rawId
		|| !userId
		|| !ValidStateValue(stateValue)
		|| (!key.isEmpty() && key.size() != kKeySize)
		|| (!keyHash.isEmpty() && keyHash.size() != kKeyHashSize)
		|| (!exponent.isEmpty() && exponent.size() != kKeySize)) {
		return std::nullopt;
	}
	auto result = ChatState();
	result.rawId = rawId;
	result.accessHash = accessHash;
	result.userId = UserId(BareId(userId));
	result.userAccessHash = userAccessHash;
	result.state = State(stateValue);
	result.out = (flags & qint32(StateFlag::Out)) != 0;
	result.discardPending = (flags & qint32(
		StateFlag::DiscardPending)) != 0;
	result.discardWithHistory
		= (flags & qint32(StateFlag::DiscardWithHistory)) != 0;
	result.mtprotoV2Seen = (flags & qint32(
		StateFlag::MtprotoV2Seen)) != 0;
	result.date = date;
	result.folderId = folderId;
	result.myLayer = myLayer;
	result.hisLayer = hisLayer;
	result.ttl = ttl;
	result.inSeqNo = inSeqNo;
	result.outSeqNo = outSeqNo;
	result.hisInSeqNo = hisInSeqNo;
	result.key = key;
	result.keyFingerprint = keyFingerprint;
	result.keyHash = keyHash;
	result.dhPrime = dhPrime;
	result.dhG = dhG;
	result.dhVersion = dhVersion;
	result.exponent = exponent;
	result.gaOrB = gaOrB;
	return result;
}

} // namespace SecretChats
