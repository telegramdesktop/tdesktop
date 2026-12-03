#include "secret_chats/secret_chats_file_access.h"

#include "base/openssl_help.h"
#include "base/unixtime.h"
#include "data/data_document.h"
#include "data/data_photo.h"
#include "data/data_secret_chat.h"
#include "data/data_session.h"
#include "history/history.h"
#include "history/history_item.h"
#include "main/main_session.h"
#include "secret_chats/secret_chats_chat.h"
#include "secret_chats/secret_chats_instance.h"
#include "secret_chats/secret_chats_lifetime.h"

namespace SecretChats {

bool ExpiredItem(not_null<const HistoryItem*> item) {
	return item->history()->peer->isSecretChat()
		&& ExpiredAt(item->ttlDestroyAt(), base::unixtime::now());
}

Fn<bool()> ItemAccessGuard(HistoryItem *item) {
	if (!item || !item->history()->peer->isSecretChat()) {
		return [] { return true; };
	}
	return [session = base::make_weak(&item->history()->session()),
		id = item->fullId()] {
		const auto item = session ? session->data().message(
			id) : nullptr;
		const auto peer = item ? item->history()->peer->asSecretChat()
			: nullptr;
		return peer
			&& !ExpiredItem(item)
			&& session->secretChats().recordAccessible(
			secretChatIdFromRawId(peer->rawId()),
				id.msg);
	};
}

uint64 Instance::localFileId(
		SecretChatId chatId,
		Storage::details::DeletionTarget target) {
	const auto identity = std::array<uint64, 3>{
		chatId.bare, uint64(target.msgId), target.randomId };
	const auto hash = openssl::Sha256(bytes::object_as_span(&identity));
	auto result = uint64();
	memcpy(&result, hash.data(), sizeof(result));
	return result;
}

uint64 Instance::remoteFileId(uint64 localId) const {
	const auto i = _fileSecrets.find(localId);
	return (i != end(_fileSecrets)) ? i->second.remoteId : 0;
}

bool Instance::registerFileSecret(
		uint64 fileId,
		FileSecret secret,
		SecretChatId chatId,
		Storage::details::DeletionTarget target,
		TimeId destroyAt) {
	Expects(secret.valid());
	const auto chat = chatByRawId(rawIdFromSecretChatId(chatId));
	const auto allowed = chatId && fileId && chat
		&& chat->recordAccessible(MsgId(target.msgId))
		&& chat->recordMatches(target.msgId, target.randomId);
	if (!allowed) {
		WipeAndClear(secret.key);
		WipeAndClear(secret.iv);
		return false;
	}
	const auto localId = localFileId(chatId, target);
	const auto i = _fileSecrets.find(localId);
	if (i != end(_fileSecrets)) {
		const auto &bound = i->second;
		if (bound.chatId != chatId
			|| bound.target != target
			|| bound.remoteId != fileId
			|| bound.secret.key != secret.key
			|| bound.secret.iv != secret.iv
			|| bound.secret.size != secret.size) {
			WipeAndClear(secret.key);
			WipeAndClear(secret.iv);
			return false;
		}
		if (i->second.destroyAt > 0
			&& (destroyAt <= 0 || i->second.destroyAt < destroyAt)) {
			destroyAt = i->second.destroyAt;
		}
		i->second.destroyAt = destroyAt;
		WipeAndClear(secret.key);
		WipeAndClear(secret.iv);
	} else {
		_fileSecrets.emplace(
			localId,
			RegisteredFile{
				std::move(secret), chatId, target, fileId, destroyAt });
	}
	_session->data().secretDocument(localId)->setSecretExpiration(destroyAt);
	_session->data().secretPhoto(localId)->setSecretExpiration(destroyAt);
	return true;
}

void Instance::setFileExpiration(uint64 fileId, TimeId destroyAt) {
	const auto i = _fileSecrets.find(fileId);
	if (i != end(_fileSecrets)
		&& destroyAt > 0
		&& (!i->second.destroyAt
			|| destroyAt < i->second.destroyAt)) {
		i->second.destroyAt = destroyAt;
	}
	_session->data().secretDocument(fileId)->setSecretExpiration(destroyAt);
	_session->data().secretPhoto(fileId)->setSecretExpiration(destroyAt);
}

bool Instance::fileAccessible(uint64 fileId) const {
	const auto i = _fileSecrets.find(fileId);
	return i != end(_fileSecrets)
		&& !ExpiredAt(i->second.destroyAt, base::unixtime::now())
		&& _session->data().secretDocument(fileId)->mediaAccessible()
		&& _session->data().secretPhoto(fileId)->mediaAccessible();
}

std::optional<FileSecret> Instance::fileSecret(uint64 fileId) const {
	const auto i = _fileSecrets.find(fileId);
	return (i != end(_fileSecrets) && fileAccessible(fileId))
		? std::make_optional(i->second.secret)
		: std::nullopt;
}

std::optional<SecretChatId> Instance::fileSecretChat(uint64 fileId) const {
	const auto i = _fileSecrets.find(fileId);
	return (i != end(_fileSecrets) && fileAccessible(fileId))
		? std::make_optional(i->second.chatId)
		: std::nullopt;
}

void Instance::releaseFileSecret(uint64 fileId) {
	const auto i = _fileSecrets.find(fileId);
	if (i != end(_fileSecrets)) {
		WipeAndClear(i->second.secret.key);
		WipeAndClear(i->second.secret.iv);
		_fileSecrets.erase(i);
	}
}

} // namespace SecretChats

bool DocumentData::mediaAccessible() const {
	return !isSecretFile()
		|| !SecretChats::ExpiredAt(
		_secretDestroyAt,
		base::unixtime::now());
}

bool PhotoData::mediaAccessible() const {
	return !isSecret()
		|| !SecretChats::ExpiredAt(
		_secretDestroyAt,
		base::unixtime::now());
}

void DocumentData::setSecretExpiration(TimeId destroyAt) {
	if (destroyAt > 0
		&& (!_secretDestroyAt || destroyAt < _secretDestroyAt)) {
		_secretDestroyAt = destroyAt;
	}
}

void PhotoData::setSecretExpiration(TimeId destroyAt) {
	if (destroyAt > 0
		&& (!_secretDestroyAt || destroyAt < _secretDestroyAt)) {
		_secretDestroyAt = destroyAt;
	}
}
