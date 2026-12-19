#include "storage/storage_account_secret_chat_drafts.h"

#include "core/version.h"
#include "secret_chats/secret_chats_encryption.h"
#include "storage/details/storage_file_utilities.h"
#include "storage/storage_account.h"
#include "storage/storage_secret_chat_context.h"

#include <gsl/gsl>

namespace Storage {
namespace {

struct DraftBytes {
	QByteArray value;

	~DraftBytes() {
		SecretChats::WipeAndClear(value);
	}
};

} // namespace

rpl::producer<> Account::secretDraftFlushRequests() {
	return secretContext().flushDrafts.events();
}

bool Account::queueSecretDraft(
		SecretChatId id,
		DraftPart part,
		QByteArray data) {
	const auto peer = peerFromSecretChat(id);
	const auto cursor = (part == DraftPart::Cursor);
	auto &map = cursor ? _draftCursorsMap : _draftsMap;
	const auto clearing = data.isEmpty();
	if (clearing && (!map.contains(peer) || map[peer])) {
		map[peer] = 0;
		writeMapQueued();
	}
	if (!hasStoredSecretChat(id) || _secretChatsIndexUnreadable) {
		SecretChats::WipeAndClear(data);
		return false;
	}
	auto &context = secretContext();
	const auto revision = ++context.draftRevision;
	const auto key = std::pair(id, cursor);
	const auto bytes = std::make_shared<DraftBytes>();
	bytes->value = std::move(data);
	context.forgetDraft(id, cursor);
	const auto retry = [=] {
		return hasStoredSecretChat(id)
			&& secretContext().deferDraft(
				id,
				cursor,
				bytes->value.size(),
				[=] {
					(void)queueSecretDraft(id, part, std::move(bytes->value));
				});
	};
	const auto accepted = context.queue.post(
		[=]() -> SecretTask<> {
		auto &versions = secretContext().draftVersions;
		const auto latest = [&] {
			const auto i = versions.find(key);
			return i != versions.end() && i->second == revision;
		};
		if (!latest() || !hasStoredSecretChat(id)) {
			co_return;
		}
		const auto written = co_await secretContext().call(
			&SecretChatStore::writeDraft,
			id,
			cursor,
			bytes->value);
		if (written && hasStoredSecretChat(id)) {
			auto &entry = _secretChatsMap[id];
			auto &value = cursor ? entry.cursor : entry.draft;
			SecretChats::WipeAndClear(value);
			value = std::move(bytes->value);
		}
		if (!latest()) {
			co_return;
		}
		versions.remove(key);
		if (!written) {
			_draftsNotReadMap.remove(peer);
			retry();
			LOG(("SecretChats Error: local draft update failed."));
			co_return;
		}
		auto &map = cursor ? _draftCursorsMap : _draftsMap;
		if (const auto i = map.find(peer); i != map.end() && !i->second) {
			map.erase(i);
			writeMapQueued();
		}
	},
		bytes->value.size(),
		SecretChatQueue::Kind::Maintenance);
	if (accepted) {
		context.draftVersions[key] = revision;
	} else {
		context.draftVersions.remove(key);
		return retry();
	}
	return true;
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
