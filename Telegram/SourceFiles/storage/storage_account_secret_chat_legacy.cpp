#include "storage/storage_account_secret_chat_legacy.h"

#include "storage/details/storage_file_utilities.h"
#include "storage/details/storage_secret_chat_file.h"
#include "storage/serialize_common.h"
#include "storage/serialize_peer.h"
#include "storage/storage_account.h"

namespace Storage {
namespace {

using namespace details;



} // namespace

bool Account::writeSecretChatState(
		SecretChatId id,
		const QByteArray &serialized) {
	Expects(!serialized.isEmpty());

	const auto &keys = ensureSecretChatEntry(id);
	auto data = EncryptedDescriptor(Serialize::bytearraySize(serialized));
	data.stream << serialized;
	auto file = FileWriteDescriptor(keys.state, _basePath, true);
	file.writeEncrypted(data, _localKey);
	if (!file.finish()) {
		LOG(
			("SecretChats Error: could not write the state of "
				"chat %1."
			).arg(rawIdFromSecretChatId(id)));
		return false;
	}
	const auto path = _basePath + ToFilePart(keys.state) + 's';
	if (!details::SyncPathToDisk(path)
		|| !details::SyncDirectoryToDisk(path)) {
		LOG(("SecretChats Error: could not sync the state of chat %1."
			).arg(rawIdFromSecretChatId(id)));
		return false;
	}
	return true;
}

details::FileReadResult Account::readSecretChatState(
		SecretChatId id) const {
	using Status = details::FileReadStatus;

	const auto i = _secretChatsMap.find(id);
	if (i == _secretChatsMap.cend() || !i->second.state) {
		return details::FileReadResult(Status::Missing);
	}
	const auto base = _basePath + ToFilePart(i->second.state);
	if (!QFile::exists(base + 's')
		&& !QFile::exists(base + '0')
		&& !QFile::exists(base + '1')) {
		return details::FileReadResult(Status::Missing);
	}
	auto state = FileReadDescriptor();
	if (!ReadEncryptedFile(
		state,
		i->second.state,
		_basePath,
		_localKey)) {
		LOG(("App Error: could not read secret chat state %1."
			).arg(rawIdFromSecretChatId(id)));
		for (const auto suffix : { 's', '0', '1' }) {
			auto file = QFile(base + suffix);
			if (file.open(QIODevice::ReadOnly)) {
				(void)file.read(1);
				if (file.error() == QFileDevice::NoError) {
					return details::FileReadResult(
						Status::Damaged);
				}
			}
		}
		return details::FileReadResult(Status::Unreadable);
	}
	auto result = QByteArray();
	state.stream >> result;
	if (state.stream.status() != QDataStream::Ok) {
		LOG(("App Error: could not parse secret chat state %1."
			).arg(rawIdFromSecretChatId(id)));
		return details::FileReadResult(Status::Damaged);
	}
	return details::FileReadResult(Status::Ok, std::move(result));
}

bool Account::readSecretChats() {
	if (!_secretChatsIndexKey) {
		return true;
	}
	auto index = FileReadDescriptor();
	if (!ReadEncryptedFile(
			index,
		_secretChatsIndexKey,
		_basePath,
		_localKey)) {
		LOG(("App Error: could not read secret chats index."));
		return false;
	}
	auto version = qint32(0);
	auto qts = qint32(-1);
	auto count = qint32(0);
	index.stream >> version >> qts >> count;
	if (!CheckStreamStatus(index.stream)
		|| version < kSecretChatsIndexVersionWithMediaCache
		|| version > kSecretChatsIndexVersion
		|| count < 0) {
		LOG(("App Error: could not parse secret chats index."));
		return false;
	}
	auto map = base::flat_map<SecretChatId, SecretChatKeys>();
	for (auto i = 0; i != count; ++i) {
		auto peerIdSerialized = quint64(0);
		auto stateKey = quint64(0);
		auto historyLogKey = quint64(0);
		auto outboxLogKey = quint64(0);
		auto keysKey = quint64(0);
		auto mediaCacheKey = quint64(0);
		index.stream
			>> peerIdSerialized
			>> stateKey
			>> historyLogKey
			>> outboxLogKey
			>> keysKey;
		if (version < kSecretChatsIndexVersion) {
			index.stream >> mediaCacheKey;
		}
		if (!CheckStreamStatus(index.stream)) {
			LOG(
				("App Error: could not parse secret chats "
					"index entries."));
			return false;
		}
		const auto peerId = DeserializePeerId(peerIdSerialized);
		if (!peerIsSecretChat(peerId)) {
			continue;
		}
		map.emplace(
			peerToSecretChat(peerId),
			SecretChatKeys{
				.state = FileKey(stateKey),
				.historyLog = FileKey(historyLogKey),
				.outboxLog = FileKey(outboxLogKey),
				.keysFile = FileKey(keysKey),
				.mediaCache = FileKey(mediaCacheKey),
			});
	}
	auto tombstones = base::flat_map<int32, bool>();
	auto tombstoneCount = qint32(0);
	index.stream >> tombstoneCount;
	if (!CheckStreamStatus(index.stream) || tombstoneCount < 0) {
		LOG(("App Error: could not parse secret chats tombstones."));
		return false;
	}
	for (auto i = 0; i != tombstoneCount; ++i) {
		auto rawId = qint32(0);
		auto deleteHistory = qint32(0);
		index.stream >> rawId >> deleteHistory;
		if (!CheckStreamStatus(index.stream)) {
			LOG(("App Error: could not parse secret chats "
				"tombstones."));
			return false;
		}
		tombstones[rawId] = (deleteHistory == 1);
	}
	auto dhVerified = QByteArray();
	index.stream >> dhVerified;
	if (!CheckStreamStatus(index.stream)) {
		LOG(("App Error: could not parse secret chats DH verdict."));
		return false;
	}
	_secretChatsMap = std::move(map);
	_secretChatsTombstones = std::move(tombstones);
	_secretChatsDhVerified = std::move(dhVerified);
	_secretChatsQts = qts;
	return true;
}

void Account::writeSecretChatsIndex() {
	if (_secretChatsIndexUnreadable) {
		LOG(("SecretChats Error: not writing the index of secret "
			"chats: "
			"the stored index could not be read."));
		return;
	}
	if (_secretChatsMap.empty()
		&& _secretChatsTombstones.empty()
		&& _secretChatsDhVerified.isEmpty()
		&& _secretChatsQts < 0) {
		if (_secretChatsIndexKey) {
			ClearKey(_secretChatsIndexKey, _basePath);
			_secretChatsIndexKey = 0;
			writeMapDelayed();
		}
		return;
	}
	if (!_secretChatsIndexKey) {
		_secretChatsIndexKey = GenerateKey(_basePath);
		_mapChanged = true;
		writeMap();
	}
	const auto size = sizeof(qint32) * 4
		+ _secretChatsMap.size() * sizeof(quint64) * 5
		+ _secretChatsTombstones.size() * sizeof(qint32) * 2
		+ Serialize::bytearraySize(_secretChatsDhVerified);
	auto data = EncryptedDescriptor(size);
	data.stream
		<< qint32(kSecretChatsIndexVersion)
		<< qint32(_secretChatsQts)
		<< qint32(_secretChatsMap.size());
	for (const auto &[id, keys] : _secretChatsMap) {
		data.stream
			<< SerializePeerId(peerFromSecretChat(id))
			<< quint64(keys.state)
			<< quint64(keys.historyLog)
			<< quint64(keys.outboxLog)
			<< quint64(keys.keysFile);
	}
	data.stream << qint32(_secretChatsTombstones.size());
	for (const auto &[rawId, deleteHistory] : _secretChatsTombstones) {
		data.stream << qint32(rawId) << qint32(deleteHistory ? 1 : 0);
	}
	data.stream << _secretChatsDhVerified;
	auto file = FileWriteDescriptor(
		_secretChatsIndexKey,
		_basePath,
		true);
	file.writeEncrypted(data, _localKey);
	if (!file.finish()) {
		LOG(
			(
			"SecretChats Error: could not write the index of "
			"secret chats."));
		return;
	}
	const auto path = _basePath + ToFilePart(_secretChatsIndexKey) + 's';
	if (!details::SyncPathToDisk(path)
		|| !details::SyncDirectoryToDisk(path)) {
		LOG(
			("SecretChats Error: could not sync the index of "
				"secret chats."));
	}
}

} // namespace Storage
