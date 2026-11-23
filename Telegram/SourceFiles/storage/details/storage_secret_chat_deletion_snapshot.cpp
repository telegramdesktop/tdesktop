#include "storage/details/storage_secret_chat_deletion_snapshot.h"

#include "secret_chats/secret_chats_encryption.h"

#include <QtCore/QDataStream>
#include <QtCore/QIODevice>
#include <algorithm>

namespace Storage::details {
namespace {

constexpr auto kMaximumSize = 8 * 1024 * 1024;
constexpr auto kMaximumOperations = 4096U;
constexpr auto kMaximumTargets = 262144U;

bool ValidOperation(const PendingDeletion &op) {
	if (!op.chatId
		|| !op.historyFileKey
		|| op.targets.empty()
		|| op.targets.size() > kMaximumTargets
		|| op.origin > DeletionOrigin::Expired
		|| (op.origin
			== DeletionOrigin::Peer)
			!= op.inbound.has_value()
		|| (op.inbound
			&& (!op.inbound->actionRandomId
				|| op.inbound->sequence < 0))) {
		return false;
	}
	if (!std::is_sorted(op.targets.begin(), op.targets.end())
		|| std::adjacent_find(
			op.targets.begin(),
			op.targets.end(),
			[](const auto &a, const auto &b) {
				return a.msgId == b.msgId;
			}) != op.targets.end()) {
		return false;
	}
	return op.targets.front().msgId > 0;
}

} // namespace

QByteArray SerializeDeletionSnapshot(const DeletionSnapshot &snapshot) {
	if (snapshot.operations.size() > kMaximumOperations) {
		return {};
	}
	auto result = QByteArray();
	auto stream = QDataStream(&result, QIODevice::WriteOnly);
	stream.setVersion(QDataStream::Qt_5_1);
	stream.setByteOrder(QDataStream::BigEndian);
	stream << snapshot.generation << quint32(snapshot.operations.size());
	auto count = quint32(0);
	auto previous = std::optional<DeletionToken>();
	for (const auto &op : snapshot.operations) {
		if (!ValidOperation(op)
			|| (previous && op.token <= *previous)
			|| op.targets.size() > kMaximumTargets - count) {
			SecretChats::WipeAndClear(result);
			return {};
		}
		previous = op.token;
		count += op.targets.size();
		stream.writeRawData(
			reinterpret_cast<const char*>(op.token.data()),
			16);
		stream << op.chatId << op.historyFileKey << quint8(op.origin);
		if (op.inbound) {
			stream
				<< op.inbound->actionRandomId
				<< op.inbound->sequence;
		}
		stream << quint32(op.targets.size());
		for (const auto &target : op.targets) {
			stream << target.msgId << target.randomId;
		}
	}
	return result;
}

std::optional<DeletionSnapshot> ParseDeletionSnapshot(
		const QByteArray &payload) {
	if (payload.size() < 12 || payload.size() > kMaximumSize) {
		return std::nullopt;
	}
	auto stream = QDataStream(payload);
	stream.setVersion(QDataStream::Qt_5_1);
	stream.setByteOrder(QDataStream::BigEndian);
	auto result = DeletionSnapshot();
	auto count = quint32(0);
	stream >> result.generation >> count;
	if (count > kMaximumOperations
		|| count > quint32(
		payload.size() / 37)) {
		return std::nullopt;
	}
	auto remaining = kMaximumTargets;
	for (auto index = quint32(0); index != count; ++index) {
		auto op = PendingDeletion();
		if (stream.readRawData(
			reinterpret_cast<char*>(op.token.data()),
			16) != 16) {
			return std::nullopt;
		}
		auto origin = quint8(0);
		stream >> op.chatId >> op.historyFileKey >> origin;
		if (origin > quint8(DeletionOrigin::Expired)) {
			return std::nullopt;
		}
		op.origin = DeletionOrigin(origin);
		if (op.origin == DeletionOrigin::Peer) {
			op.inbound.emplace();
			stream
				>> op.inbound->actionRandomId
				>> op.inbound->sequence;
		}
		auto targets = quint32(0);
		stream >> targets;
		if (!targets
			|| targets > remaining
			|| targets > quint64(
				stream.device()->bytesAvailable()) / 16) {
			return std::nullopt;
		}
		remaining -= targets;
		op.targets.resize(targets);
		for (auto &target : op.targets) {
			stream >> target.msgId >> target.randomId;
		}
		if (stream.status() != QDataStream::Ok
			|| !ValidOperation(op)
			|| (!result.operations.empty()
				&& op.token
					<= result.operations.back().token)) {
			return std::nullopt;
		}
		result.operations.push_back(std::move(op));
	}
	if (stream.status() != QDataStream::Ok || !stream.atEnd()) {
		return std::nullopt;
	}
	return result;
}

} // namespace Storage::details
