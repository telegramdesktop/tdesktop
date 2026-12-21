#include "secret_chats/secret_chats_file_access.h"

#include "base/openssl_help.h"
#include "base/unixtime.h"
#include "core/application.h"
#include "data/data_document.h"
#include "data/data_photo.h"
#include "data/data_secret_chat.h"
#include "data/data_session.h"
#include "history/history.h"
#include "history/history_item.h"
#include "main/main_session.h"
#include "media/player/media_player_instance.h"
#include "secret_chats/secret_chats_chat.h"
#include "secret_chats/secret_chats_instance.h"
#include "secret_chats/secret_chats_lifetime.h"
#include "storage/file_download_secret.h"
#include "storage/storage_account.h"

namespace SecretChats {

namespace {

constexpr auto kMaxResidentFileSecrets = 32;
constexpr auto kMaxRegisteredFiles = 1024;

[[nodiscard]] bytes::vector FileSecretHash(const FileSecret &secret) {
	return openssl::Sha256(
		bytes::make_span(secret.key),
		bytes::make_span(secret.iv),
		bytes::object_as_span(&secret.size));
}

void ApplySecretExpiration(
		Data::Session &data,
		uint64 fileId,
		TimeId destroyAt) {
	if (const auto document = data.secretDocumentIfExists(fileId)) {
		document->setSecretExpiration(destroyAt);
	}
	if (const auto photo = data.secretPhotoIfExists(fileId)) {
		photo->setSecretExpiration(destroyAt);
	}
}

[[nodiscard]] auto &TrackedExpirations() {
	static auto result = base::flat_map<
		const Main::Session*,
		base::flat_map<uint64, TimeId>>();
	return result;
}

void RecordFileExpiration(
		not_null<Main::Session*> session,
		uint64 fileId,
		TimeId destroyAt) {
	if (destroyAt <= 0) {
		return;
	}
	auto &sessions = TrackedExpirations();
	auto i = sessions.find(session.get());
	if (i == end(sessions)) {
		i = sessions.emplace(
			session.get(),
			base::flat_map<uint64, TimeId>()).first;
		session->lifetime().add([raw = session.get()] {
			TrackedExpirations().remove(raw);
		});
	}
	auto &entry = i->second[fileId];
	if (!entry || destroyAt < entry) {
		entry = destroyAt;
	}
}

void ForgetFileExpiration(
		not_null<const Main::Session*> session,
		uint64 fileId) {
	auto &sessions = TrackedExpirations();
	if (const auto i = sessions.find(session.get()); i != end(sessions)) {
		i->second.remove(fileId);
		if (i->second.empty()) {
			sessions.erase(i);
		}
	}
}

} // namespace

bool ExpiredItem(not_null<const HistoryItem*> item) {
	const auto secret = item->history()->peer->asSecretChat();
	if (!secret) {
		return false;
	}
	const auto chat = secret->session().secretChats().chatByRawId(
		secret->rawId());
	return ExpiredAt(item->ttlDestroyAt(), base::unixtime::now())
		|| (chat && chat->hidden(item->id.bare));
}

bool ThumbnailAllowed(not_null<DocumentData*> document) {
	if (!document->isSecretFile()) {
		return true;
	}
	const auto &chats = document->session().secretChats();
	return document->mediaAccessible()
		&& !Core::App().passcodeLocked()
		&& (!chats.remoteFileId(document->id)
			|| chats.fileAccessible(document->id));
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

TimeId FileExpiration(
		not_null<const Main::Session*> session,
		uint64 fileId) {
	const auto &sessions = TrackedExpirations();
	const auto i = sessions.find(session.get());
	if (i == end(sessions)) {
		return 0;
	}
	const auto j = i->second.find(fileId);
	return (j != end(i->second)) ? j->second : 0;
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
	const auto i = _registeredFiles.find(localId);
	return (i != end(_registeredFiles)) ? i->second.remoteId : 0;
}

bool Instance::registerFileSecret(
		uint64 fileId,
		FileSecret secret,
		SecretChatId chatId,
		Storage::details::DeletionTarget target,
		TimeId destroyAt) {
	Expects(secret.valid());
	const auto now = base::unixtime::now();
	const auto chat = chatByRawId(rawIdFromSecretChatId(chatId));
	const auto allowed = chatId && fileId && chat
		&& !ExpiredAt(destroyAt, now)
		&& chat->recordAccessible(MsgId(target.msgId))
		&& chat->recordMatches(target.msgId, target.randomId);
	if (!allowed) {
		WipeAndClear(secret.key);
		WipeAndClear(secret.iv);
		return false;
	}
	const auto localId = localFileId(chatId, target);
	auto hash = FileSecretHash(secret);
	const auto i = _registeredFiles.find(localId);
	if (i != end(_registeredFiles)) {
		const auto &bound = i->second;
		if (bound.chatId != chatId
			|| bound.target != target
			|| bound.remoteId != fileId
			|| bound.secretHash != hash) {
			WipeAndClear(secret.key);
			WipeAndClear(secret.iv);
			return false;
		}
		if (bound.destroyAt > 0
			&& (destroyAt <= 0 || bound.destroyAt < destroyAt)) {
			destroyAt = bound.destroyAt;
		}
		if (ExpiredAt(destroyAt, now)) {
			WipeAndClear(secret.key);
			WipeAndClear(secret.iv);
			evictFileSecret(localId);
			return false;
		}
		i->second.destroyAt = destroyAt;
		std::erase(_registeredFileOrder, localId);
		_registeredFileOrder.push_back(localId);
	} else {
		_registeredFiles.emplace(
			localId,
			RegisteredFile{
				std::move(hash), chatId, target, fileId, destroyAt });
		_registeredFileOrder.push_back(localId);
	}
	if (_fileSecrets.contains(localId)) {
		WipeAndClear(secret.key);
		WipeAndClear(secret.iv);
		std::erase(_fileSecretOrder, localId);
		_fileSecretOrder.push_back(localId);
	} else {
		if (_fileSecrets.size() == kMaxResidentFileSecrets) {
			evictFileSecret(_fileSecretOrder.front());
		}
		_fileSecrets.emplace(localId, std::move(secret));
		_fileSecretOrder.push_back(localId);
	}
	ApplySecretExpiration(_session->data(), localId, destroyAt);
	if (destroyAt > 0) {
		RecordFileExpiration(_session, localId, destroyAt);
		Storage::UpdateSecretDownloadExpiration(_session, localId, destroyAt);
	}
	if (_registeredFiles.size() > kMaxRegisteredFiles) {
		auto dead = std::vector<uint64>();
		for (const auto &[id, file] : _registeredFiles) {
			if (id == localId) {
				continue;
			}
			const auto owner = chatByRawId(
				rawIdFromSecretChatId(file.chatId));
			if (!owner
				|| ExpiredAt(file.destroyAt, now)
				|| owner->revoked(file.target)) {
				dead.push_back(id);
			}
		}
		for (const auto id : dead) {
			releaseFileSecret(id);
		}
		auto unused = std::vector<uint64>();
		for (const auto id : _registeredFileOrder) {
			if (_registeredFiles.size() - unused.size()
				<= kMaxRegisteredFiles) {
				break;
			}
			if (id != localId && !_session->data().secretMediaInUse(id)) {
				unused.push_back(id);
			}
		}
		for (const auto id : unused) {
			unregisterFileSecret(id);
		}
	}
	return true;
}

void Instance::setFileExpiration(uint64 fileId, TimeId destroyAt) {
	auto effective = destroyAt;
	const auto i = _registeredFiles.find(fileId);
	if (i != end(_registeredFiles)) {
		if (destroyAt > 0
			&& (!i->second.destroyAt
				|| i->second.destroyAt > destroyAt)) {
			i->second.destroyAt = destroyAt;
		}
		effective = i->second.destroyAt;
	}
	ApplySecretExpiration(_session->data(), fileId, destroyAt);
	if (effective > 0) {
		RecordFileExpiration(_session, fileId, effective);
		Storage::UpdateSecretDownloadExpiration(_session, fileId, effective);
		if (ExpiredAt(effective, base::unixtime::now())) {
			evictFileSecret(fileId);
		}
	}
}

void Instance::applyFileDeadlines(
		SecretChatId chatId,
		const base::flat_map<int64, TimeId> &deadlines) {
	if (deadlines.empty()) {
		return;
	}
	for (const auto &[fileId, info] : _registeredFiles) {
		if (info.chatId == chatId) {
			const auto i = deadlines.find(info.target.msgId);
			if (i != deadlines.end()) {
				setFileExpiration(fileId, i->second);
			}
		}
	}
}

bool Instance::hasFileSecret(uint64 fileId) const {
	return _fileSecrets.contains(fileId) && fileAccessible(fileId);
}

bool Instance::fileAccessible(uint64 fileId) const {
	const auto i = _registeredFiles.find(fileId);
	if (i == end(_registeredFiles)
		|| _session->local().secretChatRecordDenied(
			i->second.chatId,
			i->second.target.msgId)
		|| ExpiredAt(i->second.destroyAt, base::unixtime::now())) {
		return false;
	}
	const auto chat = chatByRawId(rawIdFromSecretChatId(i->second.chatId));
	if (!chat || chat->revoked(i->second.target)) {
		return false;
	}
	if (const auto item = _session->data().message(
			peerFromSecretChat(i->second.chatId),
			MsgId(i->second.target.msgId))) {
		if (ExpiredItem(item)) {
			return false;
		}
	}
	if (const auto document
		= _session->data().secretDocumentIfExists(fileId)) {
		if (!document->mediaAccessible()) {
			return false;
		}
	}
	if (const auto photo = _session->data().secretPhotoIfExists(fileId)) {
		if (!photo->mediaAccessible()) {
			return false;
		}
	}
	return true;
}

std::optional<FileSecret> Instance::fileSecret(uint64 fileId) const {
	if (!fileAccessible(fileId)) {
		evictFileSecret(fileId);
		return std::nullopt;
	}
	if (const auto i = _fileSecrets.find(fileId); i != end(_fileSecrets)) {
		const auto result = i->second;
		std::erase(_fileSecretOrder, fileId);
		_fileSecretOrder.push_back(fileId);
		return result;
	}
	return std::nullopt;
}

Task<bool> Instance::restoreFileSecret(uint64 fileId) {
	if (!fileAccessible(fileId)) {
		evictFileSecret(fileId);
		co_return false;
	} else if (_fileSecrets.contains(fileId)) {
		co_return true;
	}
	const auto bound = _registeredFiles.find(fileId)->second;
	const auto chat = chatByRawId(rawIdFromSecretChatId(bound.chatId));
	if (!chat) {
		co_return false;
	}
	auto result = co_await chat->readFileSecret(bound.target, bound.remoteId);
	if (!result) {
		co_return false;
	}
	const auto wipe = gsl::finally([&] {
		WipeAndClear(result->key);
		WipeAndClear(result->iv);
	});
	const auto i = _registeredFiles.find(fileId);
	if (i == end(_registeredFiles)
		|| i->second.chatId != bound.chatId
		|| i->second.target != bound.target
		|| i->second.remoteId != bound.remoteId
		|| i->second.secretHash != bound.secretHash
		|| !fileAccessible(fileId)
		|| FileSecretHash(*result) != bound.secretHash) {
		co_return false;
	}
	if (!_fileSecrets.contains(fileId)) {
		while (_fileSecrets.size() >= kMaxResidentFileSecrets
			&& !_fileSecretOrder.empty()) {
			evictFileSecret(_fileSecretOrder.front());
		}
		_fileSecrets.emplace(fileId, std::move(*result));
		_fileSecretOrder.push_back(fileId);
	}
	co_return true;
}

std::optional<SecretChatId> Instance::fileSecretChat(uint64 fileId) const {
	if (!fileAccessible(fileId)) {
		return std::nullopt;
	}
	const auto i = _registeredFiles.find(fileId);
	return (i != end(_registeredFiles))
		? std::make_optional(i->second.chatId)
		: std::nullopt;
}

void Instance::releaseFileSecret(uint64 fileId) {
	if (const auto document = _session->data().secretDocumentIfExists(
			fileId)) {
		if (const auto player = Media::Player::maybeInstance()) {
			player->stopForDocument(document);
		}
	}
	ApplySecretExpiration(_session->data(), fileId, 1);
	Storage::UpdateSecretDownloadExpiration(_session, fileId, 1);
	unregisterFileSecret(fileId);
}

void Instance::unregisterFileSecret(uint64 fileId) {
	_registeredFiles.remove(fileId);
	std::erase(_registeredFileOrder, fileId);
	ForgetFileExpiration(_session, fileId);
	evictFileSecret(fileId);
	_session->data().removeSecretDocument(fileId);
	_session->data().removeSecretPhoto(fileId);
}

void Instance::evictFileSecret(uint64 fileId) const {
	const auto i = _fileSecrets.find(fileId);
	if (i != end(_fileSecrets)) {
		WipeAndClear(i->second.key);
		WipeAndClear(i->second.iv);
		_fileSecrets.erase(i);
		std::erase(_fileSecretOrder, fileId);
	}
}

} // namespace SecretChats

bool DocumentData::mediaAccessible() const {
	return !isSecretFile()
		|| (!_secretDataScrubbed
			&& !SecretChats::ExpiredAt(
				_secretDestroyAt,
				base::unixtime::now()));
}

bool PhotoData::mediaAccessible() const {
	return !isSecret()
		|| (!_secretDataScrubbed
			&& !SecretChats::ExpiredAt(
				_secretDestroyAt,
				base::unixtime::now()));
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
