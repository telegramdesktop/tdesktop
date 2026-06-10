#include "storage/storage_account_secret_chat_legacy.h"

#include "storage/details/storage_file_utilities.h"
#include "storage/serialize_common.h"
#include "storage/serialize_peer.h"
#include "storage/storage_account.h"

namespace Storage {
namespace {

using namespace details;


} // namespace

void Account::writeSecretChatState(
		SecretChatId id,
		const QByteArray &serialized) {
	Expects(!serialized.isEmpty());

	auto i = _secretChatsMap.find(id);
	const auto registering = (i == _secretChatsMap.cend());
	if (registering) {
		i = _secretChatsMap.emplace(
			id,
			SecretChatKeys{ .state = GenerateKey(
				_basePath) }).first;
	}

	auto data = EncryptedDescriptor(Serialize::bytearraySize(serialized));
	data.stream << serialized;
	auto file = FileWriteDescriptor(i->second.state, _basePath);
	file.writeEncrypted(data, _localKey);

	if (registering) {
		writeSecretChatsIndex();
	}
}

QByteArray Account::readSecretChatState(SecretChatId id) const {
	const auto i = _secretChatsMap.find(id);
	if (i == _secretChatsMap.cend() || !i->second.state) {
		return {};
	}
	auto state = FileReadDescriptor();
	if (!ReadEncryptedFile(
		state,
		i->second.state,
		_basePath,
		_localKey)) {
		LOG(("App Error: could not read secret chat state %1."
			).arg(rawIdFromSecretChatId(id)));
		return {};
	}
	auto result = QByteArray();
	state.stream >> result;
	if (state.stream.status() != QDataStream::Ok) {
		LOG(("App Error: could not parse secret chat state %1."
			).arg(rawIdFromSecretChatId(id)));
		return {};
	}
	return result;
}

void Account::readSecretChats() {
	auto index = FileReadDescriptor();
	if (!ReadEncryptedFile(
			index,
		_secretChatsIndexKey,
		_basePath,
		_localKey)) {
		LOG(("App Error: could not read secret chats index."));
		ClearKey(_secretChatsIndexKey, _basePath);
		_secretChatsIndexKey = 0;
		writeMapDelayed();
		return;
	}
	auto version = qint32(0);
	auto qts = qint32(-1);
	auto count = qint32(0);
	index.stream >> version >> qts >> count;
	if (!CheckStreamStatus(index.stream)
		|| version != kSecretChatsIndexVersion
		|| count < 0) {
		LOG(("App Error: could not parse secret chats index."));
		return;
	}
	auto map = base::flat_map<SecretChatId, SecretChatKeys>();
	for (auto i = 0; i != count; ++i) {
		auto peerIdSerialized = quint64(0);
		auto stateKey = quint64(0);
		auto historyKey = quint64(0);
		index.stream >> peerIdSerialized >> stateKey >> historyKey;
		if (!CheckStreamStatus(index.stream)) {
			LOG(
				("App Error: could not parse secret chats "
					"index entries."));
			return;
		}
		const auto peerId = DeserializePeerId(peerIdSerialized);
		if (!peerIsSecretChat(peerId)) {
			continue;
		}
		map.emplace(
			peerToSecretChat(peerId),
			SecretChatKeys{
				.state = FileKey(stateKey),
				.history = FileKey(historyKey),
			});
	}
	_secretChatsMap = std::move(map);
	_secretChatsQts = qts;
}

void Account::writeSecretChatsIndex() {
	if (_secretChatsMap.empty() && _secretChatsQts < 0) {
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
	const auto size = sizeof(qint32) * 3
		+ _secretChatsMap.size() * sizeof(quint64) * 3;
	auto data = EncryptedDescriptor(size);
	data.stream
		<< qint32(kSecretChatsIndexVersion)
		<< qint32(_secretChatsQts)
		<< qint32(_secretChatsMap.size());
	for (const auto &[id, keys] : _secretChatsMap) {
		data.stream
			<< SerializePeerId(peerFromSecretChat(id))
			<< quint64(keys.state)
			<< quint64(keys.history);
	}
	auto file = FileWriteDescriptor(_secretChatsIndexKey, _basePath);
	file.writeEncrypted(data, _localKey);
}

} // namespace Storage
