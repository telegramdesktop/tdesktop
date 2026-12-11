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

} // namespace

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
	const auto block = qsizetype(CtrState::kBlockSize);
	const auto unpaddedSize = 4 + payload.size();
	const auto paddedSize = unpaddedSize
		+ (block - (unpaddedSize % block)) % block;
	plain.reserve(paddedSize);
	plain.append(payload);
	SecretChats::WipeAndClear(payload);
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
	const auto temp = _path + 't';
	QFile::remove(temp);
	auto file = QFile(temp);
	if (!file.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
		return DeletionPublishResult::Refused;
	}
	const auto written = file.write(output) == output.size()
		&& SyncOpenFileToDisk(file);
	file.close();
	if (!written
		|| file.error() != QFileDevice::NoError
		|| !ReplaceFileAtomic(temp, _path)) {
		QFile::remove(temp);
		return DeletionPublishResult::Refused;
	}
	return SyncDirectoryToDisk(_path)
		? DeletionPublishResult::Committed
		: DeletionPublishResult::Indeterminate;
}

} // namespace Storage::details
