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
#include "secret_chats/secret_chats_forward.h"
#include "secret_chats/secret_chats_media.h"
#include "secret_chats/secret_chats_sticker_sets.h"
#include "secret_chats/secret_chats_store.h"
#include "storage/details/storage_secret_chat_records.h"
#include "storage/file_download.h"
#include "storage/file_upload.h"
#include "storage/file_upload_secret.h"
#include "storage/localimageloader.h"
#include "storage/storage_account.h"
#include "ui/toast/toast.h"

namespace SecretChats {
struct Instance::ExistingDocumentSend : base::has_weak_ptr {
	not_null<SecretChatData*> peer;
	not_null<DocumentData*> document;
	std::shared_ptr<Data::DocumentMedia> media;
	TextWithTags caption;
	MsgId replyTo;
	bool silent = false;
	std::shared_ptr<const QString> temporary;
	std::shared_ptr<ForwardStep> forward;
	Fn<void(MsgId)> created;
	std::shared_ptr<DocumentBatch> batch;
	bool starting = true;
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
	_session->data().itemRemoved(
	) | rpl::on_next([=](not_null<const HistoryItem*> item) {
		_failedFiles.remove(item->fullId());
	}, _lifetime);
	_resyncTimer.setCallback([=] { recoverUpdates(); });
	_openRetryTimer.setCallback([=] {
		if (!postControl([=]() -> Task<> {
			auto &local = _session->local();
			if (!canRetryOpening()) {
				co_return;
			}
			if (Core::App().passcodeLocked()) {
				scheduleOpenRetry();
				co_return;
			}
			if (local.shouldRetrySecretChatOpening()) {
				co_await local.retrySecretChatMaster(
					Storage::SecretChatUnlock::Silent);
			}
			(void)co_await retryLocked();
		})) {
			scheduleOpenRetry();
		}
	});
	_session->local().secretChatDeadlines(
	) | rpl::on_next([=](const Storage::Account::SecretChatDeadline &update) {
		const auto raw = rawIdFromSecretChatId(update.chat);
		if (const auto chat = chatByRawId(raw)) {
			chat->updatePreviewDeadline(update.msgId, update.deadline);
		}
	}, _lifetime);
	Core::App().systemSleepEvents() | rpl::on_next([=] {
		if (canRetryOpening()) {
			_openRetryTimer.callOnce(2000);
		}
	}, _lifetime);
	Core::App().passcodeLockChanges(
	) | rpl::on_next([=](bool locked) {
		if (locked) {
			wipeSearchCaches();
		} else {
			if (canRetryOpening()) {
				_openRetryTimer.callOnce(1);
			}
			_deletionRetryDelay = Deletion::kInitialRetryDelay;
			scheduleDeletionRetry();
		}
	}, _lifetime);
}

Instance::~Instance() {
	for (auto &[fileId, file] : _fileSecrets) {
		WipeAndClear(file.key);
		WipeAndClear(file.iv);
	}
}

void Instance::restore() {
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

bool Instance::canRetryOpening() const {
	const auto &local = _session->local();
	return !_closing
		&& _locked
		&& !local.secretChatDatabaseVersionUnsupported()
		&& (_retryStart || local.shouldRetrySecretChatOpening());
}

void Instance::scheduleOpenRetry() {
	if (canRetryOpening()) {
		_openRetryTimer.callOnce(_openRetryDelay);
		_openRetryDelay = std::min(2 * _openRetryDelay, crl::time(30000));
	}
}

Task<> Instance::start() {
	if (_started) {
		co_return;
	}
	_started = true;
	_retryStart = false;
	beginReplayPass();
	const auto replayPassGuard = gsl::finally([&] { endReplayPass(); });
	auto &local = _session->local();
	if (!co_await local.activateSecretChats()) {
		_locked = true;
		scheduleOpenRetry();
		LOG(("SecretChats Error: local storage unavailable, secret chats are "
			"not "
			"loaded this session."));
		co_return;
	}
	if (!co_await local.loadSecretChatDeletions()) {
		_locked = true;
		_retryStart = true;
		scheduleOpenRetry();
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
		_retryStart = true;
		scheduleOpenRetry();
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
		data.chatsListLoadedEvents(
		) | rpl::filter([](Data::Folder *folder) {
			return (folder == nullptr);
		}) | rpl::take(1) | rpl::on_next([=] {
			LOG(("SecretChats Info: dialogs loaded, "
				"restoring pins and user data for %1 chats."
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
	_openRetryTimer.cancel();
	_started = false;
	_lockedUpdatesLogged = false;
	co_await start();
	if (_locked) {
		co_return false;
	}
	_openRetryDelay = 2000;
	while (!_lockedEncryption.empty() && updatesAllowed()) {
		const auto i = _lockedEncryption.begin();
		const auto chat = i->second;
		_lockedEncryption.erase(i);
		co_await applyEncryption(chat);
	}
	if (_locked) {
		co_return false;
	}
	_unlocked.fire({});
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
		const auto wipe = gsl::finally([&] { WipeState(state); });
		do {
			state.rawId = base::RandomValue<int32>();
		} while (_acceptances.contains(state.rawId)
			|| !chatIdAvailable(state.rawId));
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

Task<bool> Instance::deleteChat(
		not_null<SecretChatData*> peer,
		bool revokeHistory) {
	const auto id = peer->secretChatId();
	const auto mediaCachePath = _session->local().secretChatMediaCachePath(
		id);
	const auto i = _chats.find(id);
	const auto revoke = (i != end(_chats))
		? i->second->discardOnRemoval(revokeHistory)
		: std::nullopt;
	if (!co_await _session->local().removeSecretChat(id, revoke)) {
		LOG(("SecretChats Error: failed to delete chat %1.").arg(
			peer->rawId()));
		co_return false;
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
	co_return true;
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
		if (!valid() || data.message(id) != item) {
			co_return;
		}
		const auto opened = co_await chat->openTimedMedia(id.msg);
		if (opened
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

Task<MsgId> Instance::sendText(
		not_null<SecretChatData*> peer,
		TextWithEntities text,
		MsgId replyTo,
		bool silent) {
	const auto chat = chatByRawId(peer->rawId());
	if (!chat || chat->state().state != State::Ready) {
		LOG(("SecretChats Error: sendText into a not-ready chat %1."
			).arg(peer->rawId()));
		co_return MsgId();
	}
	co_return co_await chat->sendText(std::move(text), replyTo, silent);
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

void Instance::stopUploads() {
	if (_closing) {
		return;
	}
	++_uploadGeneration;
	_uploadQueue.reset();
	for (const auto id : base::take(_waitingUploads)) {
		cancelUpload(id);
	}
	for (const auto &weak : base::take(_uploads)) {
		if (const auto upload = weak.lock()) {
			upload->cancel();
		}
	}
	_session->local().secretFileQueue().cancel();
	_existingDocumentSends.clear();
}

void Instance::sendExistingDocument(
		not_null<SecretChatData*> peer,
		not_null<DocumentData*> document,
		TextWithTags caption,
		MsgId replyTo,
		bool silent,
		std::shared_ptr<ForwardStep> forward,
		Fn<void(MsgId)> created,
		std::shared_ptr<DocumentBatch> batch) {
	if (const auto sticker
		= document->sticker(); sticker
		&& sticker->set
		&& document->hasRemoteLocation()
		&& !document->isSecretFile()) {
		if (const auto chat = chatByRawId(peer->rawId())) {
			_stickerSets->send(
				chat,
				document,
				replyTo,
				MTP_documentEmpty(MTP_long(0)),
				forward,
				silent,
				std::move(created));
		}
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

	if (_closing) {
		return;
	}
	const auto failed = [=] {
		if (!forward) {
			Ui::Toast::Show(tr::lng_secret_message_not_saved(tr::now));
		}
	};
	if (_existingDocumentSends.size() >= 32) {
		failed();
		return;
	}
	if (!document->mediaAccessible()) {
		return;
	}
	if (!_existingDocumentTracking) {
		_existingDocumentTracking = true;
		_session->data().documentLoadProgress(
		) | rpl::filter([](not_null<DocumentData*> changed) {
			return !changed->loading();
		}) | rpl::on_next([=] {
			checkExistingDocumentSends();
		}, _lifetime);
	}
	// Keep the selection order even while reserving a download path.
	const auto media = document->createMediaView();
	const auto reserve = (document->size > Storage::kMaxFileInMemory)
		&& !media->loaded(false);
	const auto &send = _existingDocumentSends.emplace_back(
		std::make_unique<ExistingDocumentSend>(ExistingDocumentSend{
			.peer = peer,
			.document = document,
			.media = media,
			.caption = std::move(caption),
			.replyTo = replyTo,
			.silent = silent,
			.forward = forward,
			.created = std::move(created),
			.batch = std::move(batch),
		}));
	const auto weak = base::make_weak(chat);
	const auto begin = [=, entry = base::make_weak(send)](
			std::shared_ptr<const QString> path) {
		if (!entry) {
			return;
		}
		if ((reserve && !path)
			|| !weak
			|| weak->state().state != State::Ready
			|| !document->mediaAccessible()) {
			std::erase_if(_existingDocumentSends, [&](const auto &item) {
				return item.get() == entry.get();
			});
			if (reserve && !path) {
				failed();
			}
			checkExistingDocumentSends();
			return;
		}
		entry->temporary = path;
		if (!media->loaded(false)) {
			document->save(
				forward
					? Data::FileOrigin(forward->source)
					: document->stickerOrGifOrigin(),
				path ? *path : QString());
		}
		if (entry) {
			entry->starting = false;
			checkExistingDocumentSends();
		}
	};
	if (!reserve) {
		begin(nullptr);
		return;
	}
	auto &files = _session->local().secretFileQueue();
	if (!files.post(
		[begin, &files]() -> Task<> {
		begin(co_await Storage::SecretFileUpload::Reserve(files));
	},
		0,
		Storage::SecretChatQueue::Kind::File)) {
		begin(nullptr);
		LOG(("SecretChats Error: too many pending file preparations."));
	}
}

void Instance::checkExistingDocumentSends() {
	auto waiting = base::flat_set<DocumentBatch*>();
	for (auto i = begin(_existingDocumentSends)
		; i != end(_existingDocumentSends);) {
		const auto batch = (*i)->batch.get();
		if (tryFinishExistingDocumentSend(**i, waiting.contains(batch))) {
			i = _existingDocumentSends.erase(i);
		} else {
			if (batch) {
				waiting.emplace(batch);
			}
			++i;
		}
	}
}

bool Instance::tryFinishExistingDocumentSend(
		ExistingDocumentSend &send,
		bool waitForPrevious) {
	if (send.starting) {
		return false;
	}
	const auto document = send.document;
	if (!document->mediaAccessible()
		|| (send.forward && !send.forward->valid())) {
		return true;
	}
	auto plain = send.media->bytes();
	const auto path = plain.isEmpty() ? document->filepath(false) : QString();
	if (plain.isEmpty() && path.isEmpty()) {
		if (document->loading()) {
			return false;
		}
		if (!send.forward) {
			Ui::Toast::Show(tr::lng_secret_message_not_saved(tr::now));
		}
		LOG(("SecretChats Error: could not load document %1 to send."
			).arg(document->id));
		return true;
	}
	// A failed or cancelled download must settle even behind a slow track.
	if (waitForPrevious) {
		return false;
	}
	auto file = PrepareExistingDocument(
		document,
		std::move(plain),
		std::move(send.caption));
	file->filepath = path;
	file->temporaryPath = std::move(send.temporary);
	file->messageCreated = std::move(send.created);
	file->to.options.silent = send.silent;
	file->to.replyTo.messageId = FullMsgId(send.peer->id, send.replyTo);
	postFile(send.peer, std::move(file), send.forward);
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

void Instance::cancelUpload(FullMsgId localId) {
	const auto rawId = rawIdFromSecretChatId(peerToSecretChat(localId.peer));
	if (const auto chat = chatByRawId(rawId)) {
		chat->markUploadCancelled(localId.msg.bare);
	}
	_session->uploader().cancel(localId);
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
		scheduleOpenRetry();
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
	const auto &chat = data.vchat();
	if (updatesAllowed()) {
		co_await applyEncryption(chat);
	}
	if (_locked) {
		retainEncryption(chat);
	}
}

Task<> Instance::applyEncryption(const MTPEncryptedChat &chat) {
	co_await chat.match(
		[&](const MTPDencryptedChatRequested &data) -> Task<> {
		co_await acceptRequested(data);
	},
		[&](const MTPDencryptedChatEmpty &data) -> Task<> {
	co_return; },
		[&](const MTPDencryptedChatDiscarded &data) -> Task<> {
		const auto rawId = data.vid().v;
		cancelAcceptance(rawId);
		if (rawId
			&& (_started
				|| _session->local().hasStoredSecretChat(
					secretChatIdFromRawId(rawId)))) {
			const auto revoke = data.is_history_deleted();
			if (const auto live = chatByRawId(rawId)
				; live && live->mergePendingDiscard(revoke, false)) {
				const auto i = _differenceDiscards.find(rawId);
				if (i != _differenceDiscards.end()) {
					i->second |= revoke;
				}
				co_return;
			}
			if (delayDiscard(rawId, revoke)) {
				co_return;
			}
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
		TimeId observed,
		std::optional<int64> through) {
	if (!updatesAllowed()) {
		co_return;
	}
	if (const auto chat = chatByRawId(data.vchat_id().v)) {
		co_await chat->applyMessagesRead({
			.maxDate = data.vmax_date().v,
			.readAt = observed ? observed : base::unixtime::now(),
			.through = through.value_or(chat->state().lastMsgId),
		});
	}
}

void Instance::readHistory(not_null<SecretChatData*> peer) {
	const auto chat = chatByRawId(peer->rawId());
	if (chat && chat->state().lastMsgId > 0) {
		chat->requestReadTill(
			std::nullopt,
			MsgId(chat->state().lastMsgId),
			base::unixtime::now());
	}
}

void Instance::readHistoryTill(
		not_null<SecretChatData*> peer,
		not_null<HistoryItem*> till) {
	if (const auto chat = chatByRawId(peer->rawId())) {
		const auto observed = base::unixtime::now();
		chat->requestReadTill(till->date(), till->id, observed);
	}
}

Task<Data::MessagesSlice> Instance::materializeAround(
		not_null<SecretChatData*> peer,
		MsgId around,
		int before,
		int after,
		Fn<bool()> valid) {
	if (const auto chat = chatByRawId(peer->rawId())) {
		const auto visible = chat->viewGuard();
		auto slice = co_await chat->materializeAround(
			around,
			before,
			after,
			valid);
		if (slice.skippedAfter == 0
			&& visible()
			&& (!valid || valid())) {
			for (const auto &[id, retry] : _failedFiles) {
				if (id.peer == peer->id) {
					slice.ids.push_back(id);
					if (slice.fullCount) {
						++*slice.fullCount;
					}
					if (!slice.nearestToAround) {
						slice.nearestToAround = id;
					}
				}
			}
		}
		co_return slice;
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
	if (_started) {
		if (!co_await _session->local().writeSecretChatsQts(qts)) {
			_inboundStorageRefused = true;
			requestResync(qts);
			scheduleDeletionRetry();
			co_return;
		}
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
		&& !_session->local().secretChatTombstones().contains(rawId)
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

} // namespace SecretChats
