#include "storage/details/storage_secret_chat_deletion_file.h"

#include "base/openssl_help.h"
#include "secret_chats/secret_chats_encryption.h"
#include "storage/details/storage_secret_chat_master.h"
#include "storage/storage_encryption.h"

#include <QtCore/QDataStream>
#include <QtCore/QFileInfo>
#include <QtCore/QtEndian>
#include <algorithm>
#include <openssl/crypto.h>
#include <type_traits>

namespace Storage::details {
namespace {

static_assert(std::is_trivially_destructible_v<CtrState>);

constexpr auto kMaximumSize = 8 * 1024 * 1024;
constexpr auto kMaximumOperations = 4096U;
constexpr auto kMaximumTargets = 262144U;
constexpr auto kHeaderSize = 24;
constexpr auto kMacSize = 32;

bytes::const_span Span(const QByteArray &data) {
	return bytes::make_span(data);
}

QByteArray DerivedKey(
		const SecretChatMasterKey &master,
		const QByteArray &role) {
	auto derived = master.subkey(role);
	auto result = derived.first(32);
	SecretChats::WipeAndClear(derived);
	return result;
}

QByteArray Mac(const QByteArray &key, const QByteArray &data) {
	const auto value = openssl::HmacSha256(Span(key), Span(data));
	return QByteArray(
		reinterpret_cast<const char*>(value.data()),
		value.size());
}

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

SecretChatDeletionFile::SecretChatDeletionFile(
	QString path,
	const SecretChatMasterKey &master)
: _path(std::move(path))
, _master(master) {
}

DeletionReadResult SecretChatDeletionFile::read() const {
	auto file = QFile(_path);
	if (!file.exists()) {
		return { .status = FileReadStatus::Missing };
	}
	if (!file.open(QIODevice::ReadOnly)) {
		return { .status = FileReadStatus::Unreadable };
	}
	const auto size = file.size();
	if (size < kHeaderSize + 16 + kMacSize || size > kMaximumSize) {
		return { .status = FileReadStatus::Damaged };
	}
	const auto data = file.read(size);
	if (data.size() != size || file.error() != QFileDevice::NoError) {
		return { .status = FileReadStatus::Unreadable };
	}
	if (!data.startsWith("TSCD")
		|| qFromBigEndian<quint32>(data.constData() + 4) != 1) {
		return { .status = FileReadStatus::Damaged };
	}
	auto macKey = DerivedKey(_master, "deletion intent v1 mac");
	const auto seal = Mac(macKey, data.first(data.size() - kMacSize));
	SecretChats::WipeAndClear(macKey);
	if (!EqualBytes(seal, data.last(kMacSize))) {
		return { .status = FileReadStatus::Damaged };
	}
	auto plain = data.mid(kHeaderSize, size - kHeaderSize - kMacSize);
	const auto wipe = gsl::finally(
		[&] { SecretChats::WipeAndClear(
		plain); });
	if (plain.size() % CtrState::kBlockSize) {
		return { .status = FileReadStatus::Damaged };
	}
	auto key = DerivedKey(_master, "deletion intent v1 encryption");
	auto state = CtrState(Span(key), Span(data.mid(8, 16)));
	const auto wipeState = gsl::finally([&] { OPENSSL_cleanse(
		&state,
		sizeof(state)); });
	SecretChats::WipeAndClear(key);
	state.decrypt(bytes::make_detached_span(plain), 0);
	const auto length = qFromBigEndian<quint32>(plain.constData());
	if (length > quint32(plain.size() - 4)
		|| plain.size() - 4 - length >= CtrState::kBlockSize) {
		return { .status = FileReadStatus::Damaged };
	}
	auto payload = plain.mid(4, length);
	auto parsed = ParseDeletionSnapshot(payload);
	SecretChats::WipeAndClear(payload);
	if (!parsed) {
		return { .status = FileReadStatus::Damaged };
	}
	return { FileReadStatus::Ok, std::move(*parsed) };
}

DeletionPublishResult SecretChatDeletionFile::write(
		const DeletionSnapshot &snapshot) const {
	auto payload = SerializeDeletionSnapshot(snapshot);
	if (payload.isEmpty()) {
		return DeletionPublishResult::Refused;
	}
	auto plain = QByteArray(4, '\0');
	qToBigEndian(quint32(payload.size()), plain.data());
	plain.append(payload);
	SecretChats::WipeAndClear(payload);
	const auto block = CtrState::kBlockSize;
	plain.append((block - (plain.size() % block)) % block, '\0');
	const auto wipe = gsl::finally(
		[&] { SecretChats::WipeAndClear(
		plain); });
	if (plain.size() + kHeaderSize + kMacSize > kMaximumSize) {
		return DeletionPublishResult::Refused;
	}
	auto output = QByteArray("TSCD\0\0\0\1", 8);
	auto iv = QByteArray(16, '\0');
	bytes::set_random(bytes::make_detached_span(iv));
	auto key = DerivedKey(_master, "deletion intent v1 encryption");
	auto state = CtrState(Span(key), Span(iv));
	const auto wipeState = gsl::finally([&] { OPENSSL_cleanse(
		&state,
		sizeof(state)); });
	SecretChats::WipeAndClear(key);
	state.encrypt(bytes::make_detached_span(plain), 0);
	output.append(iv).append(plain);
	auto macKey = DerivedKey(_master, "deletion intent v1 mac");
	output.append(Mac(macKey, output));
	SecretChats::WipeAndClear(macKey);
	auto file = QFile(_path + 't');
	if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
		return DeletionPublishResult::Refused;
	}
	const auto written = file.write(output) == output.size()
		&& SyncOpenFileToDisk(file);
	file.close();
	if (!written
		|| file.error() != QFileDevice::NoError
		|| !ReplaceFileAtomic(_path + 't', _path)) {
		return DeletionPublishResult::Refused;
	}
	return SyncDirectoryToDisk(_path)
		? DeletionPublishResult::Committed
		: DeletionPublishResult::Indeterminate;
}

} // namespace Storage::details
