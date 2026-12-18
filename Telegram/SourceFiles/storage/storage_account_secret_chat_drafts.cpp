#include "storage/storage_account_secret_chat_drafts.h"

#include "core/version.h"
#include "secret_chats/secret_chats_encryption.h"
#include "storage/details/storage_file_utilities.h"
#include "storage/storage_account.h"
#include "storage/storage_secret_chat_context.h"

#include <gsl/gsl>

namespace Storage {
bool Account::queueSecretDraft(
		SecretChatId id,
		DraftPart part,
		QByteArray data) {
	const auto peer = peerFromSecretChat(id);
	const auto cursor = (part == DraftPart::Cursor);
	auto &map = cursor ? _draftCursorsMap : _draftsMap;
	const auto clearing = data.isEmpty();
	if (clearing && (!map.contains(peer) || !map[peer])) {
		map[peer] = 0;
		writeMapQueued();
	}
	if (!hasStoredSecretChat(id) || _secretChatsIndexUnreadable) {
		SecretChats::WipeAndClear(data);
		return false;
	}
	const auto size = size_t(data.size());
	return secretChatQueue().post(
		[
		this,
		id,
		peer,
		cursor,
		data = std::move(data)
	]() mutable -> SecretTask<> {
		const auto wipe = gsl::finally([&] {
			SecretChats::WipeAndClear(data);
		});
		if (!hasStoredSecretChat(id)) {
			co_return;
		}
		if (!co_await secretContext().call(
				&SecretChatStore::writeDraft,
				id,
				cursor,
				data)) {
			_draftsNotReadMap.emplace(peer, true);
			LOG(("SecretChats Error: local draft update failed."));
			co_return;
		}
		auto &entry = _secretChatsMap[id];
		auto &value = cursor ? entry.cursor : entry.draft;
		SecretChats::WipeAndClear(value);
		value = std::move(data);
		auto &map = cursor ? _draftCursorsMap : _draftsMap;
		if (const auto i = map.find(peer); i != map.end() && !i->second) {
			map.erase(i);
			writeMapQueued();
		}
	},
		size);
}

bool Account::writeDraftFile(
		PeerId peer,
		DraftPart part,
		details::EncryptedDescriptor &data) {
	if (peerIsSecretChat(peer)) {
		const auto wipeData = gsl::finally([&] {
			data.finish();
			SecretChats::WipeAndClear(data.data);
		});
		return queueSecretDraft(
			peerToSecretChat(peer),
			part,
			data.data.mid(sizeof(quint32)));
	}
	auto &map = (part == DraftPart::Text) ? _draftsMap : _draftCursorsMap;
	auto i = map.find(peer);
	if (i == map.end()) {
		i = map.emplace(peer, details::GenerateKey(_basePath)).first;
		writeMapQueued();
	}
	auto file = details::FileWriteDescriptor(i->second, _basePath);
	file.writeEncrypted(data, _localKey);
	return true;
}

bool Account::clearDraftFile(PeerId peer, DraftPart part) {
	if (peerIsSecretChat(peer)) {
		return queueSecretDraft(peerToSecretChat(peer), part, {});
	}
	auto &map = (part == DraftPart::Text) ? _draftsMap : _draftCursorsMap;
	if (const auto i = map.find(peer); i != map.end()) {
		details::ClearKey(i->second, _basePath);
		map.erase(i);
		writeMapDelayed();
	}
	return true;
}

bool Account::readDraftFile(
		PeerId peer,
		DraftPart part,
		details::FileReadDescriptor &data) {
	if (!peerIsSecretChat(peer)) {
		const auto &map = (part == DraftPart::Text)
			? _draftsMap
			: _draftCursorsMap;
		const auto i = map.find(peer);
		if (i == map.end()) {
			return false;
		} else if (ReadEncryptedFile(data, i->second, _basePath, _localKey)) {
			return true;
		}
		(void)clearDraftFile(peer, part);
		return false;
	}
	const auto id = peerToSecretChat(peer);
	const auto &map = (part == DraftPart::Text)
		? _draftsMap
		: _draftCursorsMap;
	if (const auto i = map.find(peer);
			i != map.end() && i->second == FileKey(0)) {
		return false;
	}
	const auto i = _secretChatsMap.find(id);
	if (_secretChatsIndexUnreadable || i == _secretChatsMap.end()) {
		return false;
	}
	const auto &bytes = (part == DraftPart::Text)
		? i->second.draft
		: i->second.cursor;
	if (bytes.isEmpty()) {
		return false;
	}
	data.version = AppVersion;
	data.data = bytes;
	data.buffer.setBuffer(&data.data);
	data.buffer.open(QIODevice::ReadOnly);
	data.stream.setDevice(&data.buffer);
	data.stream.setVersion(QDataStream::Qt_5_1);
	return true;
}

} // namespace Storage
