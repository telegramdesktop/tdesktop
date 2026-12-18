/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "secret_chats/secret_chats_instance.h"

#include "api/api_authorizations.h"
#include "api/api_common.h"
#include "api/api_updates.h"
#include "apiwrap.h"
#include "base/openssl_help.h"
#include "base/random.h"
#include "base/unixtime.h"
#include "core/application.h"
#include "data/data_document.h"
#include "data/data_document_media.h"
#include "data/data_file_origin.h"
#include "data/data_photo.h"
#include "data/data_secret_chat.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "history/history.h"
#include "history/history_item.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "mtproto/mtproto_dh_utils.h"
#include "secret_chats/secret_chats_chat.h"
#include "secret_chats/secret_chats_encryption.h"
#include "secret_chats/secret_chats_media.h"
#include "secret_chats/secret_chats_send_retry.h"
#include "secret_chats/secret_chats_sticker_sets.h"
#include "secret_chats/secret_chats_store.h"
#include "storage/details/storage_secret_chat_keystore.h"
#include "storage/details/storage_secret_chat_records.h"
#include "storage/file_download.h"
#include "storage/file_upload.h"
#include "storage/file_upload_prepare.h"
#include "storage/localimageloader.h"
#include "storage/storage_account.h"
#include "ui/text/text_utilities.h"
#include "ui/item_text_options.h"

#include <QtCore/QDir>

namespace SecretChats {
namespace {

constexpr auto kAssumedPeerLayer = 73;
constexpr auto kEncryptedBigFileThreshold = int64(10) * 1024 * 1024;

const auto kSendTempPrefix = u"tdesktop_secret_send_"_q;
const auto kSendTempLockSuffix = u".lock"_q;

void RemoveSendTempFile(
		const QString &path,
		std::unique_ptr<Storage::details::SecretChatStoreLock> &lock) {
	if (!path.isEmpty()) {
		QFile(path).remove();
	}
	lock.reset();
	if (!path.isEmpty()) {
		QFile(path + kSendTempLockSuffix).remove();
	}
}

void RemoveStaleSendFiles() {
	const auto temp = QDir::temp();
	for (const auto &info : temp.entryInfoList(
			{ kSendTempPrefix + u"*"_q },
			QDir::Files | QDir::Hidden)) {
		const auto path = info.filePath();
		if (path.endsWith(kSendTempLockSuffix)) {
			continue;
		}
		const auto lockPath = path + kSendTempLockSuffix;
		if (auto lock
			= Storage::details::SecretChatStoreLock::AcquirePath(lockPath)) {
			QFile(path).remove();
			lock.reset();
			QFile(lockPath).remove();
		}
	}
}

} // namespace

struct Instance::ExistingDocumentSend {
	not_null<SecretChatData*> peer;
	not_null<DocumentData*> document;
	std::shared_ptr<Data::DocumentMedia> media;
	TextWithTags caption;
	MsgId replyTo;
	QString tempPath;
	std::unique_ptr<Storage::details::SecretChatStoreLock> tempLock;
};

Instance::Instance(not_null<Main::Session*> session)
: _session(session)
, _stickerSets(std::make_unique<StickerSets>(session))
, _qts(session->local().secretChatsQts())
, _qtsGapTimer([=] {
	if (!postControl([=]() -> Task<> {
		checkQtsGap();
		co_return;
	})) {
		requestResync();
	}
})
, _receivedQueueTimer([=] {
	if (!postControl([=] { return sendReceivedQueue(); }) && !_closing) {
		_receivedQueueTimer.callOnce(kQtsGapWait);
	}
})
, _deletionTimer([=] {
	if (!postControl([=] { return retryDeletions(); }) && !_closing) {
		_deletionTimer.callOnce(_deletionRetryDelay);
	}
}) {
	_resyncTimer.setCallback([=] { recoverUpdates(); });
	_session->local().secretChatDeadlines(
	) | rpl::on_next([=](const Storage::Account::SecretChatDeadline &update) {
		const auto raw = rawIdFromSecretChatId(update.chat);
		if (const auto chat = chatByRawId(raw)) {
			chat->updatePreviewDeadline(update.msgId, update.deadline);
		}
	}, _lifetime);
	Core::App().passcodeLockChanges(
	) | rpl::on_next([=](bool locked) {
		if (locked) {
			wipeSearchCaches();
		} else {
			_deletionRetryDelay = Deletion::kInitialRetryDelay;
			scheduleDeletionRetry();
		}
	}, _lifetime);
}

Instance::~Instance() {
	for (const auto &send : _existingDocumentSends) {
		RemoveSendTempFile(send->tempPath, send->tempLock);
	}
	for (auto &[fileId, file] : _fileSecrets) {
		WipeAndClear(file.key);
		WipeAndClear(file.iv);
	}
}

void Instance::restore() {
	crl::async([] { RemoveStaleSendFiles(); });
	_session->api().authorizations().reload();
	post([=]() -> Task<> {
		auto &local = _session->local();
		co_await local.openSecretChats();
		_qts = local.secretChatsQts();
		if (local.hasSecretChatDatabase()) {
			co_await start();
		}
		_loading = false;
	});
}

Task<> Instance::start() {
	if (_started) {
		co_return;
	}
	_started = true;
	beginReplayPass();
	const auto replayPassGuard = gsl::finally([&] { endReplayPass(); });
	auto &local = _session->local();
	if (!co_await local.activateSecretChats()) {
		_locked = true;
		LOG(("SecretChats Error: local storage unavailable, secret chats are "
			"not "
			"loaded this session."));
		co_return;
	}
	if (!co_await local.loadSecretChatDeletions()) {
		_locked = true;
		LOG(
			("SecretChats Error: deletion intent storage "
				"unavailable."));
		co_return;
	}
	_locked = false;
	if (local.secretChatsQts() >= 0) {
		_qts = local.secretChatsQts();
	} else if (!co_await local.writeSecretChatsQts(_qts)) {
		_locked = true;
		co_return;
	}
	scheduleDeletionRetry();
	for (const auto id : local.secretChatsIds()) {
		co_await loadStoredChat(id);
		co_await replayDeferredInbound(id);
	}
	co_await deliverDeletionActions();
	scheduleDeletionRetry();

	auto &data = _session->data();
	if (!data.chatsListLoaded()) {
		LOG(("SecretChats Info: deferring %1 chats until dialogs "
			"load."
			).arg(_chats.size()));
		data.chatsListLoadedEvents(
		) | rpl::filter([](Data::Folder *folder) {
			return (folder == nullptr);
		}) | rpl::take(1) | rpl::on_next([=] {
			LOG(("SecretChats Info: dialogs loaded, "
				"revealing %1 chats."
				).arg(_chats.size()));
			for (const auto &[id, chat] : _chats) {
				chat->showInChatList();
				chat->captureUserSnapshot();
				chat->ensureUserLoaded();
				chat->notifyNameChanged();
				chat->refreshServiceMessages();
			}
		}, _lifetime);
	}

	for (const auto &[rawId, deleteHistory]
		: _session->local().secretChatTombstones()) {
		LOG(
			("SecretChats Info: resuming discard of chat "
				"%1.").arg(
			rawId));
		sendTombstonedDiscard(rawId, deleteHistory);
	}
}

Task<bool> Instance::retryLocked() {
	if (!_locked && updatesAllowed()) {
		co_return true;
	}
	_started = false;
	_lockedUpdatesLogged = false;
	co_await start();
	if (_locked) {
		co_return false;
	}
	_session->updates().getDifference();
	co_return true;
}

bool Instance::takeQuarantinePrompt() {
	if (_quarantinePrompted || !_locked) {
		return false;
	} else if (!_session->local().hasSecretChatDatabase()) {
		return false;
	}
	_quarantinePrompted = true;
	return true;
}

Task<> Instance::startChat(
		not_null<UserData*> user,
		Fn<void(not_null<SecretChatData*>)> done,
		Fn<void(const QString &)> fail) {
	co_await start();
	if (!updatesAllowed()) {
		fail(u"secret chats are locked on this machine"_q);
		co_return;
	}
	withDhConfig(
		[=](const DhConfig &config, bytes::const_span random) -> Task<> {
		auto modexp = MTP::CreateModExp(
			config.g,
			config.p,
			random);

		auto state = ChatState();
		do {
			state.rawId = base::RandomValue<int32>();
		} while (!chatIdAvailable(state.rawId));
		state.userId = peerToUser(user->id).bare;
		state.userAccessHash = user->accessHash();
		state.state = State::Requesting;
		state.out = true;
		state.date = base::unixtime::now();
		state.hisLayer = kAssumedPeerLayer;
		state.dhPrime = QByteArray(
			reinterpret_cast<const char*>(config.p.data()),
			config.p.size());
		state.dhG = config.g;
		state.dhVersion = config.version;
		state.exponent = QByteArray(
			reinterpret_cast<const char*>(
				modexp.randomPower.data()),
			modexp.randomPower.size());
		state.gaOrB = QByteArray(
			reinterpret_cast<const char*>(modexp.modexp.data()),
			modexp.modexp.size());
		bytes::set_with_const(modexp.randomPower, gsl::byte());

		if (!co_await saveState(state)) {
			WipeState(state);
			fail(u"could not save the secret chat"_q);
			co_return;
		}
		const auto chat = co_await emplaceChat(std::move(state));
		chat->sendRequest();
		done(chat->peer());
	},
		fail);
}

Task<> Instance::discard(
		not_null<SecretChatData*> peer,
		bool deleteHistory) {
	if (const auto chat = chatByRawId(peer->rawId())) {
		co_await chat->discard(deleteHistory);
	}
}

Task<> Instance::deleteChat(
		not_null<SecretChatData*> peer,
		bool revokeHistory) {
	const auto id = peer->secretChatId();
	const auto mediaCachePath = _session->local().secretChatMediaCachePath(
		id);
	const auto i = _chats.find(id);
	const auto revoke = (i != end(_chats)
		&& i->second->state().state != State::Closed)
		? std::make_optional(revokeHistory)
		: std::nullopt;
	if (!co_await _session->local().removeSecretChat(id, revoke)) {
		LOG(("SecretChats Error: failed to delete chat %1.").arg(
			peer->rawId()));
		co_return;
	}
	if (revoke) {
		sendTombstonedDiscard(peer->rawId(), *revoke);
	}
	if (i != end(_chats)) {
		i->second->wipeSecrets();
		_chats.erase(i);
	}
	_chatStorageRetries.remove(id);
	_deferredInboundRetry.remove(id);
	_unknownKeyRetry.remove(id);
	_replayDeferredAgain.remove(id);
	peer->setState(SecretChatState::Closed);
	wipeChatMedia(id, mediaCachePath);
	_session->data().deleteConversationLocally(peer);
}

Task<> Instance::discardWithTombstone(int32 rawId, bool deleteHistory) {
	if (co_await _session->local().addSecretChatTombstone(
		rawId,
		deleteHistory)) {
		sendTombstonedDiscard(rawId, deleteHistory);
	}
}

void Instance::sendTombstonedDiscard(int32 rawId, bool deleteHistory) {
	using Flag = MTPmessages_DiscardEncryption::Flag;
	const auto flags = MTP_flags(
		deleteHistory ? Flag::f_delete_history : Flag(0));
	_session->api().request(
		MTPmessages_DiscardEncryption(
			flags,
			MTP_int(rawId))).done([=] {
		post([=] {
			return _session->local().removeSecretChatTombstone(rawId);
		});
	}).fail([=](const MTP::Error &error) {
		LOG(("SecretChats Error: discardEncryption for %1 failed: %2."
			).arg(
				rawId
			).arg(error.type()));
		if (!error.type().startsWith(u"FLOOD_WAIT"_q)) {
			post([=] {
			return _session->local().removeSecretChatTombstone(rawId);
		});
		}
	}).send();
}

Task<Storage::DeletionResult> Instance::deleteMessages(
		not_null<SecretChatData*> peer,
		const std::vector<int64> &msgIds) {
	if (const auto chat = chatByRawId(peer->rawId())) {
		co_return co_await chat->deleteMessages(msgIds);
	}
	co_return {};
}

Task<bool> Instance::clearHistory(
		not_null<SecretChatData*> peer,
		bool revoke) {
	if (const auto chat = chatByRawId(peer->rawId())) {
		co_return co_await chat->flushHistory(revoke);
	}
	co_return true;
}

Task<> Instance::setTTL(not_null<SecretChatData*> peer, int32 ttl) {
	if (const auto chat = chatByRawId(peer->rawId())) {
		co_await chat->setTTL(ttl);
	}
}

Task<bool> Instance::openTimedMedia(
		not_null<SecretChatData*> peer,
		MsgId msgId) {
	if (const auto chat = chatByRawId(peer->rawId())) {
		co_return co_await chat->openTimedMedia(msgId);
	}
	co_return false;
}

bool OpenTimedMedia(
		not_null<HistoryItem*> item,
		Fn<void()> ready,
		Fn<bool()> requested) {
	const auto history = item->history();
	const auto secret = history->peer->asSecretChat();
	if (!secret) {
		return true;
	}
	const auto chat = history->session().secretChats().chatByRawId(
		secret->rawId());
	if (!chat
		|| Core::App().passcodeLocked()
		|| !chat->recordAccessible(item->id)) {
		return false;
	}
	if (chat->mediaOpenAllowed(item->id)) {
		return true;
	}
	const auto id = item->fullId();
	const auto valid = [visible = chat->viewGuard(), requested] {
		return visible() && (!requested || requested());
	};
	chat->post([=]() -> Task<> {
		auto &data = chat->peer()->session().data();
		if (valid()
			&& data.message(id) == item
			&& co_await chat->openTimedMedia(id.msg)
			&& valid()
			&& data.message(id) == item
			&& chat->mediaOpenAllowed(id.msg)
			&& ready) {
			ready();
		}
	});
	return false;
}

int32 TimedMediaTtl(not_null<HistoryItem*> item) {
	const auto history = item->history();
	if (const auto secret = history->peer->asSecretChat()) {
		const auto chat
			= history->session().secretChats().chatByRawId(
			secret->rawId());
		return chat ? chat->mediaTtl(item->id) : 0;
	}
	return 0;
}

QString LogoutWarningText(Main::Session *session) {
	return (session && session->secretChats().hasChats())
		? tr::lng_secret_chat_logout_warning(tr::now)
		: QString();
}

Task<bool> Instance::sendText(
		not_null<SecretChatData*> peer,
		TextWithEntities text,
		MsgId replyTo) {
	const auto chat = chatByRawId(peer->rawId());
	if (!chat || chat->state().state != State::Ready) {
		LOG(("SecretChats Error: sendText into a not-ready chat %1."
			).arg(peer->rawId()));
		co_return false;
	}
	co_return co_await chat->sendText(std::move(text), replyTo);
}

Task<> Instance::sendFile(
		not_null<SecretChatData*> peer,
		std::shared_ptr<FilePrepareResult> file) {
	const auto chat = chatByRawId(peer->rawId());
	if (!chat || !chat->id() || chat->state().state != State::Ready) {
		LOG(("SecretChats Error: sendFile into a not-ready chat %1."
			).arg(peer->rawId()));
		co_return;
	}
	if (Storage::NeedsUploadPreparation(*file)) {
		LOG(("SecretChats Error: unfinished file preparation."));
		co_return;
	}
	auto plain = QByteArray();
	if (file->type == SendMediaType::Photo) {
		auto plainSize = 0;
		for (const auto &part : file->fileparts) {
			plainSize += part.size();
		}
		plain.reserve(plainSize);
		for (const auto &part : file->fileparts) {
			plain.append(part);
		}
	} else {
		plain = std::move(file->content);
		if (plain.isEmpty() && !file->filepath.isEmpty()) {
			auto disk = QFile(file->filepath);
			if (disk.open(QIODevice::ReadOnly)) {
				plain = disk.readAll();
				if (disk.error() != QFileDevice::NoError
					|| plain.size() != disk.size()) {
					WipeAndClear(plain);
					co_return;
				}
			}
		}
	}
	if (plain.isEmpty()) {
		LOG(("SecretChats Error: empty file for chat "
			"%1.").arg(peer->rawId()));
		co_return;
	}
	auto secret = GenerateFileSecret(plain.size());
	const auto wipeSecret = gsl::finally([&] {
		WipeAndClear(secret.key);
		WipeAndClear(secret.iv);
	});
	auto caption = TextWithEntities{
		file->caption.text,
		TextUtilities::ConvertTextTagsToEntities(file->caption.tags),
	};
	const auto prepareFlags = Ui::ItemTextOptions(
		_session->data().history(peer),
		_session->user()).flags;
	TextUtilities::PrepareForSending(caption, prepareFlags);
	TextUtilities::Trim(caption);
	const auto media = BuildOutgoingMedia(*file, secret, caption.text);
	if (!media) {
		LOG(("SecretChats Error: could not build media for chat %1."
			).arg(peer->rawId()));
		co_return;
	}
	auto preview = MaterializedMedia();
	if (file->type == SendMediaType::Photo) {
		preview.photo = _session->data().processPhoto(
			file->photo, file->photoThumbs, chat->id());
	} else {
		preview.document = _session->data().processDocument(
			file->document, nullptr, chat->id());
	}

	file->videoCover.reset();
	EncryptFileContentsInPlace(secret, plain);
	file->filepath = QString();
	file->filesize = plain.size();
	file->bigFileThresholdOverride = kEncryptedBigFileThreshold;
	for (auto &part : file->thumbparts) {
		WipeAndClear(part);
	}
	file->thumbparts.clear();
	file->thumbmd5.clear();
	if (file->type == SendMediaType::Photo) {
		for (auto &part : file->fileparts) {
			WipeAndClear(part);
		}
		file->fileparts.clear();
		file->setFileData(plain);
	} else {
		file->content = std::move(plain);
	}

	const auto album = file->album.lock();
	const auto groupedId = album ? album->groupId : uint64(0);
	const auto replyTo = (file->to.replyTo.messageId.peer == peer->id)
		? file->to.replyTo.messageId.msg
		: MsgId();
	const auto fingerprint = FileFingerprint(secret);
	const auto start = [=](not_null<Chat*> target) -> Task<bool> {
		const auto itemId = co_await target->sendFile(
			file->id,
			fingerprint,
			*media,
			caption,
			preview,
			groupedId,
			replyTo,
			int32(file->to.options.ttlSeconds));
		if (!itemId) {
			co_return false;
		}
		target->peer()->session().uploader().upload(*itemId, file);
		co_return true;
	};
	if (!co_await start(chat)) {
		OfferFileSendRetry(chat, start);
	}
}

void Instance::sendSticker(
		not_null<SecretChatData*> peer,
		const MTPDocument &document,
		MsgId replyTo) {
	const auto chat = chatByRawId(peer->rawId());
	if (!chat || chat->state().state != State::Ready) {
		LOG(("SecretChats Error: sendSticker into a not-ready chat "
			"%1."
			).arg(peer->rawId()));
		return;
	}
	if (document.type() == mtpc_document) {
		_stickerSets->send(
			chat,
			_session->data().processDocument(document),
			replyTo,
			document);
	}
}

void Instance::sendSticker(
		not_null<SecretChatData*> peer,
		not_null<DocumentData*> document,
		MsgId replyTo) {
	const auto chat = chatByRawId(peer->rawId());
	if (!chat || chat->state().state != State::Ready) {
		LOG(("SecretChats Error: sendSticker into a not-ready chat "
			"%1."
			).arg(peer->rawId()));
		return;
	}
	_stickerSets->send(chat, document, replyTo);
}

void Instance::sendExistingDocument(
		not_null<SecretChatData*> peer,
		not_null<DocumentData*> document,
		TextWithTags caption,
		MsgId replyTo) {
	if (const auto sticker
		= document->sticker(); sticker
		&& sticker->set
		&& document->hasRemoteLocation()
		&& !document->isSecretFile()) {
		sendSticker(peer, document, replyTo);
		return;
	}
	const auto chat = chatByRawId(peer->rawId());
	if (!chat || chat->state().state != State::Ready) {
		LOG(
			("SecretChats Error: sendExistingDocument into a "
				"not-ready "
			"chat %1.").arg(peer->rawId()));
		return;
	}

	auto send = std::make_unique<ExistingDocumentSend>(
		ExistingDocumentSend{
			.peer = peer,
			.document = document,
			.media = document->createMediaView(),
			.caption = std::move(caption),
			.replyTo = replyTo,
		});
	if (!_existingDocumentTracking) {
		_existingDocumentTracking = true;
		_session->downloaderTaskFinished(
		) | rpl::on_next([=] {
			checkExistingDocumentSends();
		}, _lifetime);
	}
	if (document->size > Storage::kMaxFileInMemory) {
		send->tempPath = QDir::temp().filePath(
			kSendTempPrefix
				+ QString::number(
				base::RandomValue<uint64>()));
		send->tempLock = Storage::details::SecretChatStoreLock::AcquirePath(
			send->tempPath + kSendTempLockSuffix);
		if (!send->tempLock) {
			LOG(("SecretChats Error: could not lock temporary send file."));
			return;
		}
	}
	const auto path = send->tempPath;
	_existingDocumentSends.push_back(std::move(send));
	document->save(document->stickerOrGifOrigin(), path);
	checkExistingDocumentSends();
}

void Instance::checkExistingDocumentSends() {
	for (auto i = begin(_existingDocumentSends)
		; i != end(_existingDocumentSends);) {
		if (tryFinishExistingDocumentSend(**i)) {
			i = _existingDocumentSends.erase(i);
		} else {
			++i;
		}
	}
}

bool Instance::tryFinishExistingDocumentSend(ExistingDocumentSend &send) {
	const auto document = send.document;
	auto plain = send.media->bytes();
	if (plain.isEmpty()) {
		const auto path = document->filepath(true);
		if (!path.isEmpty()) {
			auto disk = QFile(path);
			if (disk.open(QIODevice::ReadOnly)) {
				plain = disk.readAll();
			}
		}
	}
	if (plain.isEmpty()) {
		if (document->loading()) {
			return false;
		}
		LOG(("SecretChats Error: could not load document %1 to send."
			).arg(document->id));
	} else {
		const auto prepared = PrepareExistingDocument(
			document,
			std::move(plain),
			std::move(send.caption));
		prepared->to.replyTo.messageId = FullMsgId(
			send.peer->id,
			send.replyTo);
		postFile(send.peer, std::move(prepared));
	}
	RemoveSendTempFile(send.tempPath, send.tempLock);
	return true;
}

Task<> Instance::sendUploadedFile(
		FullMsgId localId,
		const Api::RemoteFileInfo &info) {
	const auto rawId = rawIdFromSecretChatId(
		peerToSecretChat(
		localId.peer));
	if (const auto chat = chatByRawId(rawId)) {
		co_await chat->sendUploadedFile(localId.msg.bare, info);
	}
}

Task<> Instance::failUploadedFile(FullMsgId localId) {
	const auto rawId = rawIdFromSecretChatId(
		peerToSecretChat(
		localId.peer));
	if (const auto chat = chatByRawId(rawId)) {
		co_await chat->failUploadedFile(localId.msg.bare);
	}
}

bool Instance::updatesAllowed() {
	if (!_started) {
		return true;
	}
	if (!_locked) {
		if (_session->local().secretChatsProtection()
			!= Storage::Account::SecretChatsProtection::Locked) {
			return true;
		}
		_locked = true;
	}
	if (!_lockedUpdatesLogged) {
		_lockedUpdatesLogged = true;
		LOG(("SecretChats Error: local storage unavailable, ignoring secret "
			"chat "
			"updates until the keystore returns."));
	}
	return false;
}

Task<> Instance::handleUpdate(const MTPDupdateEncryption &data) {
	if (!updatesAllowed()) {
		co_return;
	}
	const auto &chat = data.vchat();
	co_await chat.match(
		[&](const MTPDencryptedChatRequested &data) -> Task<> {
		co_await acceptRequested(data);
	},
		[&](const MTPDencryptedChatEmpty &data) -> Task<> {
	co_return; },
		[&](const MTPDencryptedChatDiscarded &data) -> Task<> {
		const auto rawId = data.vid().v;
		if (rawId
			&& (_started
				|| _session->local().hasStoredSecretChat(
					secretChatIdFromRawId(rawId)))) {
			co_await applyDifference(
				{},
				std::max(qts(), 0),
				{
					{ rawId, data.is_history_deleted() },
				});
		}
	},
		[&](const auto &data) -> Task<> {
		if (const auto existing = co_await loadStoredChat(
			secretChatIdFromRawId(data.vid().v))) {
			co_await existing->apply(chat);
			co_await replayDeferredInbound(
				secretChatIdFromRawId(data.vid().v));
		} else {
			LOG(("SecretChats Info: update for unknown chat %1."
				).arg(data.vid().v));
		}
	});
}

Task<> Instance::handleUpdate(const MTPDupdateEncryptedChatTyping &data) {
	if (!updatesAllowed()) {
		co_return;
	}
	if (const auto chat = chatByRawId(data.vchat_id().v)) {
		chat->applyTyping();
	}
}

Task<> Instance::handleUpdate(
		const MTPDupdateEncryptedMessagesRead &data,
		TimeId observed) {
	if (!updatesAllowed()) {
		co_return;
	}
	if (const auto chat = chatByRawId(data.vchat_id().v)) {
		co_await chat->applyMessagesRead(
			data.vmax_date().v,
			observed ? observed : base::unixtime::now());
	}
}

Task<> Instance::readHistory(
		not_null<SecretChatData*> peer,
		TimeId observed) {
	if (const auto chat = chatByRawId(peer->rawId())) {
		co_await chat->readHistory(observed);
	}
}

void Instance::readHistoryTill(
		not_null<SecretChatData*> peer,
		not_null<HistoryItem*> till) {
	if (const auto chat = chatByRawId(peer->rawId())) {
		const auto observed = base::unixtime::now();
		chat->post([chat, date = till->date(), id = till->id, observed] {
			return chat->readHistoryTill(date, id, observed);
		});
	}
}

Task<Data::MessagesSlice> Instance::materializeAround(
		not_null<SecretChatData*> peer,
		MsgId around,
		int before,
		int after,
		Fn<bool()> valid) {
	if (const auto chat = chatByRawId(peer->rawId())) {
		co_return co_await chat->materializeAround(
			around,
			before,
			after,
			std::move(valid));
	}
	co_return {};
}

bool Instance::replacingHistoryWindow(
		not_null<SecretChatData*> peer) const {
	const auto chat = chatByRawId(peer->rawId());
	return chat && chat->replacingHistoryWindow();
}

Task<MsgId> Instance::firstUnreadMsgId(not_null<SecretChatData*> peer) const {
	if (const auto chat = chatByRawId(peer->rawId())) {
		co_return co_await chat->firstUnreadMsgId();
	}
	co_return MsgId(0);
}

void Instance::sendTyping(not_null<SecretChatData*> peer, bool typing) {
	if (const auto chat = chatByRawId(peer->rawId())) {
		chat->sendTyping(typing);
	}
}

Task<> Instance::seedQts(int32 qts) {
	if (!updatesAllowed()
		|| _inboundStorageRefused
		|| _resyncNeeded
		|| _qts >= 0
		|| qts <= 0) {
		co_return;
	}
	if (_started && !co_await _session->local().writeSecretChatsQts(qts)) {
		_inboundStorageRefused = true;
		requestResync(qts);
		scheduleDeletionRetry();
		co_return;
	}
	_qts = qts;
}

void Instance::wipeSearchCaches() {
	for (const auto &[id, chat] : _chats) {
		chat->invalidateViews();
	}
}

Task<bool> Instance::saveState(ChatState &state) {
	auto snapshot = SerializeState(state);
	auto keys = SerializeStateKeys(state);
	const auto wipe = gsl::finally([&] {
		WipeAndClear(snapshot);
		WipeAndClear(keys);
	});
	co_return co_await _session->local().writeSecretChatSession(
		SecretChatIdOf(state),
		snapshot,
		keys);
}

Task<bool> Instance::writeHead(
		SecretChatId id,
		int64 msgId,
		const QByteArray &head) {
	co_return co_await _session->local().writeSecretChatHead(id, msgId, head);
}

auto Instance::writeHistoryPayload(
	SecretChatId id,
	int64 msgId,
	const QByteArray &payload,
	bool update)
-> Task<std::optional<Storage::details::SecretChatLogLocation>> {
	co_return co_await _session->local().writeSecretChatHistoryPayload(
		id,
		msgId,
		payload,
		update);
}

auto Instance::loadHistoryPayloads(
		SecretChatId id,
		const std::vector<std::pair<
			int64,
		Storage::details::SecretChatLogLocation>> &requests)
			-> Task<std::optional<std::vector<QByteArray>>> {
	co_return co_await _session->local().readSecretChatHistoryPayloads(
		id,
		requests);
}

Task<bool> Instance::removeHistoryRecords(
		SecretChatId id,
		const std::vector<int64> &msgIds) {
	co_return co_await _session->local().removeSecretChatHistoryRecords(
		id,
		msgIds);
}

Task<bool> Instance::clearHistory(SecretChatId id) {
	co_return co_await _session->local().clearSecretChatHistory(id);
}

Task<bool> Instance::logOutbox(
		SecretChatId id,
		const Storage::details::SecretChatLogOp &op) {
	co_return co_await _session->local().writeSecretChatOutbox(id, op);
}

Chat *Instance::chatByRawId(int32 rawId) const {
	const auto i = _chats.find(secretChatIdFromRawId(rawId));
	return (i != end(_chats)) ? i->second.get() : nullptr;
}

void Instance::wipeChatMedia(
		SecretChatId id,
		const QString &mediaCachePath) {
	_session->data().removeSecretChatMediaCache(id, mediaCachePath);
	auto files = std::vector<uint64>();
	for (const auto &[fileId, file] : _registeredFiles) {
		if (file.chatId == id) {
			files.push_back(fileId);
		}
	}
	for (const auto fileId : files) {
		releaseFileSecret(fileId);
	}
}

bool Instance::chatIdAvailable(int32 rawId) const {
	if (!rawId) {
		return false;
	}
	const auto id = secretChatIdFromRawId(rawId);
	return !_chats.contains(id)
		&& !_session->local().hasStoredSecretChat(id)
		&& !_session->data().peerLoaded(peerFromSecretChat(id));
}

Task<not_null<Chat*>> Instance::emplaceChat(ChatState &&state) {
	const auto id = SecretChatIdOf(state);
	const auto i = _chats.emplace(
		id,
		std::make_unique<Chat>(this, std::move(state))).first;
	const auto chat = i->second.get();
	co_await chat->initialize();
	co_return chat;
}

void Instance::withDhConfig(
		DhConfigUser done,
		Fn<void(const QString &)> fail) {
	if (_dhWaiters.size() >= Storage::SecretChatQueue::kMaxJobs) {
		fail(u"Too many pending secret chat requests."_q);
		return;
	}
	_dhWaiters.emplace_back(std::move(done), std::move(fail));
	if (!_dhRequestId) {
		requestDhConfig();
	}
}

void Instance::requestDhConfig() {
	Expects(!_dhWaiters.empty());

	_dhRequestId = _session->api().request(
		MTPmessages_GetDhConfig(
			MTP_int(_dhConfig.version),
			MTP_int(MTP::ModExpFirst::kRandomPowerSize)
		)).done([=](const MTPmessages_DhConfig &result) {
		const auto random = result.match([&](
				const MTPDmessages_dhConfig &data)
			-> bytes::const_span {
			auto prime = bytes::make_vector(data.vp().v);
			const auto g = data.vg().v;
			const auto digest = openssl::Sha256(
				bytes::object_as_span(&g),
				prime);
			const auto hash = QByteArray(
				reinterpret_cast<const char*>(digest.data()),
				digest.size());
			auto &local = _session->local();
			if (local.secretChatsDhVerified() != hash) {
				const auto started = crl::now();
				if (!MTP::IsPrimeAndGood(prime, g)) {
					LOG(("SecretChats Error: "
						"bad p/g in dhConfig."));
					return {};
				}
				LOG(("SecretChats Info: "
					"verified DH config in %1ms."
					).arg(crl::now() - started));
				post([=] {
					return _session->local().setSecretChatsDhVerified(hash);
				});
			}
			_dhConfig.g = g;
			_dhConfig.p = std::move(prime);
			_dhConfig.version = data.vversion().v;
			return bytes::make_span(data.vrandom().v);
		}, [&](const MTPDmessages_dhConfigNotModified &data)
		-> bytes::const_span {
			if (!_dhConfig.g || _dhConfig.p.empty()) {
				LOG(
					("SecretChats Error: "
						"dhConfigNotModified "
						"on zero."));
				return {};
			}
			return bytes::make_span(data.vrandom().v);
		});
		if (random.size() != MTP::ModExpFirst::kRandomPowerSize) {
			_dhRequestId = 0;
			const auto waiters = base::take(_dhWaiters);
			for (const auto &[done, fail] : waiters) {
				fail(u"Bad DH config received."_q);
			}
			return;
		}

		Assert(!_dhWaiters.empty());
		const auto [done, fail] = std::move(_dhWaiters.front());
		_dhWaiters.erase(_dhWaiters.begin());
		if (!postControl(
			[
			done = std::move(done),
			config = _dhConfig,
			bytes = bytes::make_vector(random)
		]() mutable -> Task<> {
			const auto wipe = gsl::finally([&] {
				bytes::set_with_const(bytes, gsl::byte());
			});
			co_await done(config, bytes);
		},
			random.size() + _dhConfig.p.size())) {
			fail(u"Storage busy."_q);
		}
		_dhRequestId = 0;
		if (!_dhWaiters.empty()) {
			requestDhConfig();
		}
	}).fail([=](const MTP::Error &error) {
		_dhRequestId = 0;
		const auto waiters = base::take(_dhWaiters);
		for (const auto &[done, fail] : waiters) {
			fail(error.type());
		}
	}).send();
}

Task<> Instance::acceptRequested(const MTPDencryptedChatRequested &data) {
	if (!updatesAllowed()) {
		co_return;
	}
	const auto rawId = data.vid().v;
	const auto adminId = UserId(data.vadmin_id());
	if (!adminId
		|| adminId.bare > PeerId::kChatTypeMask
		|| !chatIdAvailable(rawId)) {
		co_return;
	} else if (UserId(data.vparticipant_id()) != _session->userId()) {
		LOG(
			("SecretChats Error: "
			"encryptedChatRequested %1 for another "
			"participant.").arg(
			rawId));
		co_return;
	} else if (adminId == _session->userId()) {
		LOG(("SecretChats Error: "
			"encryptedChatRequested %1 from self.").arg(rawId));
		co_return;
	}
	co_await start();
	if (!updatesAllowed()) {
		co_return;
	}
	if (_session->api().authorizations().secretChatsDisabledHere()) {
		LOG(("SecretChats Info: declined request %1, accepting is "
			"disabled."
			).arg(rawId));
		co_await discardWithTombstone(rawId, false);
		co_return;
	}
	const auto accessHash = data.vaccess_hash().v;
	const auto date = data.vdate().v;
	const auto folderId = data.vfolder_id().value_or_empty();
	const auto ga = data.vg_a().v;
	withDhConfig(
		[=](const DhConfig &config, bytes::const_span random) -> Task<> {
		if (!chatIdAvailable(rawId)) {
			co_return;
		}
		if (_session->api().authorizations().secretChatsDisabledHere()) {
			co_await discardWithTombstone(rawId, false);
			co_return;
		}
		auto modexp = MTP::CreateModExp(config.g, config.p, random);
		const auto wipe = gsl::finally([&] {
			bytes::set_with_const(modexp.randomPower, gsl::byte());
		});

		auto computed = MTP::CreateAuthKey(
			bytes::make_span(ga),
			modexp.randomPower,
			config.p);
		if (computed.empty()) {
			LOG(
				("SecretChats Error: "
					"bad g_a in request %1.").arg(
				rawId));
			co_return;
		}

		auto state = ChatState();
		state.rawId = rawId;
		state.accessHash = accessHash;
		state.userId = adminId.bare;
		state.state = State::Accepting;
		state.out = false;
		state.date = date;
		state.folderId = folderId;
		state.hisLayer = kAssumedPeerLayer;
		state.dhPrime = QByteArray(
			reinterpret_cast<const char*>(config.p.data()),
			config.p.size());
		state.dhG = config.g;
		state.dhVersion = config.version;
		state.key = LeftPaddedKey(std::move(computed));
		state.keyFingerprint = KeyFingerprint(
			bytes::make_span(
			state.key));
		state.gaOrB = QByteArray(
			reinterpret_cast<const char*>(modexp.modexp.data()),
			modexp.modexp.size());

		const auto chat = co_await emplaceChat(std::move(state));
		co_await chat->sendAccept();
	},
		[=](const QString &error) {
		LOG(("SecretChats Error: dhConfig for request %1 failed: %2"
			).arg(rawId).arg(error));
	});
}

} // namespace SecretChats
