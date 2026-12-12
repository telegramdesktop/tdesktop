#include "storage/storage_account_secret_chat_drafts.h"

#include "core/version.h"
#include "secret_chats/secret_chats_encryption.h"
#include "storage/details/storage_file_utilities.h"
#include "storage/storage_account.h"

#include <gsl/gsl>

namespace Storage {
namespace {

using Collection = details::SecretChatDatabase::Collection;

} // namespace

bool Account::writeDraftFile(
		PeerId peer,
		DraftPart part,
		details::EncryptedDescriptor &data) {
	if (peerIsSecretChat(peer)) {
		const auto wipeData = gsl::finally([&] {
			data.finish();
			SecretChats::WipeAndClear(data.data);
		});
		const auto id = peerToSecretChat(peer);
		if (!hasStoredSecretChat(id) || _secretChatsIndexUnreadable) {
			LOG(("SecretChats Error: could not save local draft."));
			return false;
		}
		const auto db = secretChatDatabase();
		auto payload = data.data.mid(sizeof(quint32));
		const auto wipe = gsl::finally(
			[&] { SecretChats::WipeAndClear(payload); });
		if (!db || !db->put(id.bare, Collection::Draft, int(part), payload)) {
			LOG(("SecretChats Error: could not save local draft."));
			return false;
		}
		return true;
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
		const auto id = peerToSecretChat(peer);
		if (!hasStoredSecretChat(id) || _secretChatsIndexUnreadable) {
			LOG(("SecretChats Error: could not clear local draft."));
			return false;
		}
		const auto db = secretChatDatabase();
		if (!db || !db->erase(id.bare, Collection::Draft, int(part))) {
			LOG(("SecretChats Error: could not clear local draft."));
			return false;
		}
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
	const auto db = hasStoredSecretChat(id) && !_secretChatsIndexUnreadable
		? secretChatDatabase()
		: nullptr;
	auto bytes = db
		? db->get(id.bare, Collection::Draft, int(part))
		: std::nullopt;
	if (!bytes || bytes->isEmpty()) {
		return false;
	}
	data.version = AppVersion;
	data.data = std::move(*bytes);
	data.buffer.setBuffer(&data.data);
	data.buffer.open(QIODevice::ReadOnly);
	data.stream.setDevice(&data.buffer);
	data.stream.setVersion(QDataStream::Qt_5_1);
	return true;
}

bool Account::migrateSecretDrafts() {
	for (const auto &[id, entry] : _secretChatsMap) {
		_draftsNotReadMap.emplace(peerFromSecretChat(id), true);
	}
	return true;
}

} // namespace Storage
