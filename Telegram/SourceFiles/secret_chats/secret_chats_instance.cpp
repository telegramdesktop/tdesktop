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
#include "secret_chats/secret_chats_store.h"
#include "secret_scheme.h"
#include "storage/details/storage_secret_chat_records.h"
#include "storage/file_download.h"
#include "storage/file_upload.h"
#include "storage/localimageloader.h"
#include "storage/storage_account.h"
#include "storage/storage_domain.h"
#include "ui/text/text_utilities.h"
#include "ui/item_text_options.h"

#include <QtCore/QDateTime>
#include <QtCore/QDir>

namespace SecretChats {
namespace {

constexpr auto kQtsGapWait = crl::time(700);
constexpr auto kReceivedQueueDelay = crl::time(1000);

constexpr auto kAssumedPeerLayer = 73;
constexpr auto kEncryptedBigFileThreshold = int64(10) * 1024 * 1024;

const auto kSendTempPrefix = u"tdesktop_secret_send_"_q;
const auto kProcessStart = QDateTime::currentDateTime();

void RemoveSendTempFile(const QString &path) {
	if (!path.isEmpty()) {
		QFile(path).remove();
	}
}

void RemoveStaleSendFiles() {
	const auto temp = QDir::temp();
	for (const auto &info : temp.entryInfoList(
			{ kSendTempPrefix + u"*"_q },
			QDir::Files | QDir::Hidden)) {
		if (info.lastModified() < kProcessStart) {
			QFile(info.filePath()).remove();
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
};

Instance::Instance(not_null<Main::Session*> session)
: _session(session)
, _qts(session->local().secretChatsQts())
, _qtsGapTimer([=] { checkQtsGap(); })
, _receivedQueueTimer([=] { sendReceivedQueue(); })
, _deletionTimer([=] { retryDeletions(); }) {
	_session->domainLocal().localPasscodeChanged(
	) | rpl::on_next([=] {
		[[maybe_unused]] const auto unlocked = retryLocked();
	}, _lifetime);
	Core::App().passcodeLockChanges(
	) | rpl::on_next([=](bool locked) {
		if (locked) {
			_deletionTimer.cancel();
			wipeSearchCaches();
		} else {
			_deletionRetryDelay = 1000;
			scheduleDeletionRetry();
		}
	}, _lifetime);
}

Instance::~Instance() {
	for (const auto &send : _existingDocumentSends) {
		RemoveSendTempFile(send->tempPath);
	}
	for (auto &[fileId, file] : _fileSecrets) {
		WipeAndClear(file.secret.key);
		WipeAndClear(file.secret.iv);
	}
}

void Instance::start() {
	if (_started) {
		return;
	}
	_started = true;
	RemoveStaleSendFiles();
	auto &local = _session->local();
	if (local.secretChatsProtection()
		== Storage::Account::SecretChatsProtection::Locked) {
		_locked = true;
		LOG(("SecretChats Error: master key locked, secret chats are "
			"not "
			"loaded this session."));
		return;
	}
	if (!local.loadSecretChatDeletions()) {
		_locked = true;
		LOG(
			("SecretChats Error: deletion intent storage "
				"unavailable."));
		return;
	}
	_locked = false;
	_qts = local.secretChatsQts();
	scheduleDeletionRetry();
	for (const auto id : local.secretChatsIds()) {
		const auto rawId = rawIdFromSecretChatId(id);
		auto stored = local.readSecretChatSession(id);
		if (!stored) {
			LOG(
				("SecretChats Error: could not read session "
					"%1.").arg(
				rawId));
			continue;
		}
		const auto wipe = gsl::finally([&] {
			WipeAndClear(stored->first);
			WipeAndClear(stored->second);
		});
		auto state = DeserializeState(stored->first);
		if (!state
			|| state->rawId != rawId
			|| !ApplyStateKeys(
			*state,
			stored->second)
			|| !HasRequiredKeyMaterial(*state)) {
			LOG(
				("SecretChats Error: invalid session "
					"%1.").arg(
				rawId));
			continue;
		}
		LOG(
			("SecretChats Info: loaded chat %1, state %2, "
				"fingerprint %3."
			).arg(
				state->rawId
			).arg(
				int(state->state)
			).arg(state->keyFingerprint));
		auto loaded = false;
		auto pending = local.readSecretChatOutbox(id, &loaded);
		if (!loaded) {
			LOG(
				("SecretChats Error: chat %1 has an "
					"unreadable outbox.").arg(
				rawId));
			continue;
		}
		state->outbox.clear();
		state->outbox.reserve(pending.size());
		for (auto &payload : pending) {
			state->outbox.push_back(
				*DeserializeOutboxOp(
				payload));
			WipeAndClear(payload);
		}
		ranges::sort(state->outbox, {}, &OutboxOp::seq);
		emplaceChat(std::move(*state))->resume();
	}
	deliverDeletionActions();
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

	_session->api().authorizations().reload();

	for (const auto &[rawId, deleteHistory]
		: _session->local().secretChatTombstones()) {
		LOG(
			("SecretChats Info: resuming discard of chat "
				"%1.").arg(
			rawId));
		sendTombstonedDiscard(rawId, deleteHistory);
	}
}

bool Instance::retryLocked() {
	if (!_locked) {
		return true;
	}
	_started = false;
	_lockedUpdatesLogged = false;
	start();
	_lockStateChanges.fire({});
	if (_locked) {
		return false;
	}
	if (base::take(_lostUpdatesWhileLocked)) {
		abortOnLostUpdates();
	}
	_session->updates().getDifference();
	return true;
}

bool Instance::takeQuarantinePrompt() {
	if (_quarantinePrompted || !_locked) {
		return false;
	} else if (_session->local().secretChatsIds().empty()) {
		return false;
	}
	_quarantinePrompted = true;
	return true;
}

rpl::producer<> Instance::lockStateChanges() const {
	return _lockStateChanges.events();
}

void Instance::startChat(
		not_null<UserData*> user,
		Fn<void(not_null<SecretChatData*>)> done,
		Fn<void(const QString &)> fail) {
	if (_session->local().secretChatsProtection()
		== Storage::Account::SecretChatsProtection::Locked) {
		fail(u"secret chats are locked on this machine"_q);
		return;
	}
	withDhConfig(
		[=](const DhConfig &config, bytes::const_span random) {
		auto modexp = MTP::CreateModExp(
			config.g,
			config.p,
			random);

		auto state = ChatState();
		do {
			state.rawId = base::RandomValue<int32>();
		} while (!state.rawId || chatByRawId(state.rawId));
		state.userId = peerToUser(user->id).bare;
		state.userAccessHash = user->accessHash();
		state.state = State::Requesting;
		state.out = true;
		state.date = base::unixtime::now();
		state.myLayer = SecretApi::details::kCurrentLayer;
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

		if (!saveState(state)) {
			WipeState(state);
			fail(u"could not save the secret chat"_q);
			return;
		}
		const auto chat = emplaceChat(std::move(state));
		chat->sendRequest();
		done(chat->peer());
	},
		fail);
}

void Instance::discard(
		not_null<SecretChatData*> peer,
		bool deleteHistory) {
	if (const auto chat = chatByRawId(peer->rawId())) {
		chat->discard(deleteHistory);
	}
}

void Instance::deleteChat(
		not_null<SecretChatData*> peer,
		bool revokeHistory) {
	const auto id = peer->secretChatId();
	const auto i = _chats.find(id);
	const auto revoke = (i != end(_chats)
		&& i->second->state().state != State::Closed)
		? std::make_optional(revokeHistory)
		: std::nullopt;
	if (!_session->local().removeSecretChat(id, revoke)) {
		LOG(("SecretChats Error: failed to delete chat %1.").arg(
			peer->rawId()));
		return;
	}
	if (revoke) {
		sendTombstonedDiscard(peer->rawId(), *revoke);
	}
	if (i != end(_chats)) {
		i->second->wipeSecrets();
		_chats.erase(i);
	}
	peer->setState(SecretChatState::Closed);
	wipeChatMedia(id);
	_session->data().deleteConversationLocally(peer);
}

void Instance::discardWithTombstone(int32 rawId, bool deleteHistory) {
	if (_session->local().addSecretChatTombstone(rawId, deleteHistory)) {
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
		_session->local().removeSecretChatTombstone(rawId);
	}).fail([=](const MTP::Error &error) {
		LOG(("SecretChats Error: discardEncryption for %1 failed: %2."
			).arg(
				rawId
			).arg(error.type()));
		if (!error.type().startsWith(u"FLOOD_WAIT"_q)) {
			_session->local().removeSecretChatTombstone(rawId);
		}
	}).send();
}

Storage::DeletionResult Instance::deleteMessages(
		not_null<SecretChatData*> peer,
		const std::vector<int64> &msgIds) {
	if (const auto chat = chatByRawId(peer->rawId())) {
		return chat->deleteMessages(msgIds);
	}
	return {};
}

bool Instance::clearHistory(not_null<SecretChatData*> peer, bool revoke) {
	if (const auto chat = chatByRawId(peer->rawId())) {
		return chat->flushHistory(revoke);
	}
	return true;
}

void Instance::setTTL(not_null<SecretChatData*> peer, int32 ttl) {
	if (const auto chat = chatByRawId(peer->rawId())) {
		chat->setTTL(ttl);
	}
}

bool Instance::openTimedMedia(not_null<SecretChatData*> peer, MsgId msgId) {
	if (const auto chat = chatByRawId(peer->rawId())) {
		return chat->openTimedMedia(msgId);
	}
	return false;
}

bool OpenTimedMedia(not_null<HistoryItem*> item) {
	const auto history = item->history();
	if (const auto secret = history->peer->asSecretChat()) {
		return history->session().secretChats().openTimedMedia(
			secret,
			item->id);
	}
	return true;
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

void Instance::sendText(
		not_null<SecretChatData*> peer,
		const TextWithEntities &text,
		MsgId replyTo) {
	const auto chat = chatByRawId(peer->rawId());
	if (!chat || chat->state().state != State::Ready) {
		LOG(("SecretChats Error: sendText into a not-ready chat %1."
			).arg(peer->rawId()));
		return;
	}
	chat->sendText(text, replyTo);
}

void Instance::sendFile(
		not_null<SecretChatData*> peer,
		std::shared_ptr<FilePrepareResult> file,
		DocumentData *previewDocument) {
	const auto chat = chatByRawId(peer->rawId());
	if (!chat || chat->state().state != State::Ready) {
		LOG(("SecretChats Error: sendFile into a not-ready chat %1."
			).arg(peer->rawId()));
		return;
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
			}
		}
	}
	if (plain.isEmpty()) {
		LOG(("SecretChats Error: empty file for chat "
			"%1.").arg(peer->rawId()));
		return;
	}
	const auto secret = GenerateFileSecret(plain.size());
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
		return;
	}
	if (file->type == SendMediaType::Photo
		&& !file->photoThumbs.empty()) {
		_session->data().processPhoto(
			file->photo,
			file->photoThumbs,
			chat->id());
	}
	const auto ttl = file->to.options.ttlSeconds
		? int32(file->to.options.ttlSeconds)
		: chat->state().ttl;
	const auto covered = CoveredMedia(*media, ttl);
	const auto previewMedia = MTPMessageMedia([&] {
		if (file->type == SendMediaType::Photo) {
			using Flag = MTPDmessageMediaPhoto::Flag;
			return MTP_messageMediaPhoto(
				MTP_flags(Flag::f_photo
					| (covered
						? Flag::f_spoiler
						: Flag())),
				file->photo,
				MTPint(),
				MTPDocument());
		}
		using Flag = MTPDmessageMediaDocument::Flag;
		return MTP_messageMediaDocument(
			MTP_flags(Flag::f_document
				| (covered ? Flag::f_spoiler : Flag())),
			file->document,
			MTPVector<MTPDocument>(),
			MTPPhoto(),
			MTPint(),
			MTPint());
	}());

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
	const auto itemId = chat->sendFile(
		file->id,
		secret,
		*media,
		caption,
		previewMedia,
		previewDocument,
		groupedId,
		replyTo,
		int32(file->to.options.ttlSeconds));
	if (!itemId) {
		return;
	}
	_session->uploader().upload(*itemId, file);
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
	const auto media = BuildExternalDocument(document);
	if (!media) {
		LOG(("SecretChats Error: bad sticker for chat "
			"%1.").arg(peer->rawId()));
		return;
	}
	chat->sendSticker(
		_session->data().processDocument(document),
		*media,
		replyTo);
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
	const auto media = BuildExternalDocument(document);
	if (!media) {
		LOG(("SecretChats Error: bad sticker for chat "
			"%1.").arg(peer->rawId()));
		return;
	}
	chat->sendSticker(document, *media, replyTo);
}

void Instance::sendExistingDocument(
		not_null<SecretChatData*> peer,
		not_null<DocumentData*> document,
		TextWithTags caption,
		MsgId replyTo) {
	if (const auto sticker
		= document->sticker(); sticker
		&& sticker->set) {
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
	const auto raw = send.get();
	_existingDocumentSends.push_back(std::move(send));
	if (document->size > Storage::kMaxFileInMemory) {
		raw->tempPath = QDir::temp().filePath(
			kSendTempPrefix
				+ QString::number(
				base::RandomValue<uint64>()));
		document->save(document->stickerOrGifOrigin(), raw->tempPath);
	} else {
		document->save(document->stickerOrGifOrigin(), QString());
	}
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
		sendFile(send.peer, prepared, document);
	}
	RemoveSendTempFile(send.tempPath);
	return true;
}

void Instance::sendUploadedFile(
		FullMsgId localId,
		const Api::RemoteFileInfo &info) {
	const auto rawId = rawIdFromSecretChatId(
		peerToSecretChat(
		localId.peer));
	if (const auto chat = chatByRawId(rawId)) {
		chat->sendUploadedFile(localId.msg.bare, info);
	}
}

void Instance::failUploadedFile(FullMsgId localId) {
	const auto rawId = rawIdFromSecretChatId(
		peerToSecretChat(
		localId.peer));
	if (const auto chat = chatByRawId(rawId)) {
		chat->failUploadedFile(localId.msg.bare);
	}
}

bool Instance::updatesAllowed() {
	if (!_locked
		&& _session->local().secretChatsProtection()
			!= Storage::Account::SecretChatsProtection::Locked) {
		return true;
	}
	if (!_lockedUpdatesLogged) {
		_lockedUpdatesLogged = true;
		LOG(("SecretChats Error: master key locked, ignoring secret "
			"chat "
			"updates until the keystore returns."));
	}
	return false;
}

void Instance::handleUpdate(const MTPDupdateEncryption &data) {
	if (!updatesAllowed()) {
		return;
	}
	const auto &chat = data.vchat();
	chat.match([&](const MTPDencryptedChatRequested &data) {
		acceptRequested(data);
	}, [&](const MTPDencryptedChatEmpty &data) {
	}, [&](const auto &data) {
		if (const auto existing = chatByRawId(data.vid().v)) {
			existing->apply(chat);
		} else {
			LOG(("SecretChats Info: update for unknown chat %1."
				).arg(data.vid().v));
		}
	});
}

void Instance::handleUpdate(const MTPDupdateNewEncryptedMessage &data) {
	if (!updatesAllowed()) {
		return;
	}
	const auto qts = data.vqts().v;
	if (_qts >= 0 && qts <= _qts) {
		return;
	}
	if (_inboundStorageRefused) {
		_pendingMessages.emplace(qts, data.vmessage());
		scheduleDeletionRetry();
		return;
	}
	if (_qts >= 0 && qts != _qts + 1) {
		_pendingMessages.emplace(qts, data.vmessage());
		if (!_qtsGapTimer.isActive()) {
			_qtsGapTimer.callOnce(kQtsGapWait);
		}
		return;
	}
	if (processMessage(data.vmessage()) == InboundAdmission::RetryStorage
		|| !advanceQts(qts)) {
		_pendingMessages.emplace(qts, data.vmessage());
		_inboundStorageRefused = true;
		scheduleDeletionRetry();
		return;
	}
	while (!_pendingMessages.empty()
		&& _pendingMessages.begin()->first == _qts + 1) {
		if (processMessage(_pendingMessages.begin()->second)
			== InboundAdmission::RetryStorage
			|| !advanceQts(_pendingMessages.begin()->first)) {
			_inboundStorageRefused = true;
			scheduleDeletionRetry();
			break;
		}
		_pendingMessages.erase(_pendingMessages.begin());
	}
	if (_pendingMessages.empty()) {
		_qtsGapTimer.cancel();
	}
}

void Instance::handleUpdate(const MTPDupdateEncryptedChatTyping &data) {
	if (!updatesAllowed()) {
		return;
	}
	if (const auto chat = chatByRawId(data.vchat_id().v)) {
		chat->applyTyping();
	}
}

void Instance::handleUpdate(const MTPDupdateEncryptedMessagesRead &data) {
	if (!updatesAllowed()) {
		return;
	}
	if (const auto chat = chatByRawId(data.vchat_id().v)) {
		chat->applyMessagesRead(
			data.vmax_date().v,
			base::unixtime::now());
	}
}

void Instance::readHistory(not_null<SecretChatData*> peer) {
	if (const auto chat = chatByRawId(peer->rawId())) {
		chat->readHistory();
	}
}

void Instance::readHistoryTill(
		not_null<SecretChatData*> peer,
		not_null<HistoryItem*> till) {
	if (const auto chat = chatByRawId(peer->rawId())) {
		chat->readHistoryTill(till);
	}
}

void Instance::ensureFullyMaterialized(not_null<SecretChatData*> peer) {
	if (const auto chat = chatByRawId(peer->rawId())) {
		chat->ensureFullyMaterialized();
	}
}

SecretMaterializedWindow Instance::materializeAround(
		not_null<SecretChatData*> peer,
		MsgId around,
		int before,
		int after) {
	if (const auto chat = chatByRawId(peer->rawId())) {
		chat->materializeAround(around, before, after);
		const auto bounds = chat->materializedWindow();
		return {
			.fullCount = int(chat->records().size()),
			.from = bounds.from,
			.till = bounds.till,
		};
	}
	return {};
}

int Instance::recordIndexByMsgId(
		not_null<SecretChatData*> peer,
		MsgId msgId) const {
	if (const auto chat = chatByRawId(peer->rawId())) {
		return chat->recordIndexByMsgId(msgId);
	}
	return 0;
}

MsgId Instance::firstUnreadMsgId(not_null<SecretChatData*> peer) const {
	if (const auto chat = chatByRawId(peer->rawId())) {
		return chat->firstUnreadMsgId();
	}
	return MsgId(0);
}

void Instance::sendTyping(not_null<SecretChatData*> peer, bool typing) {
	if (const auto chat = chatByRawId(peer->rawId())) {
		chat->sendTyping(typing);
	}
}

void Instance::seedQts(int32 qts) {
	if (!updatesAllowed() || _inboundStorageRefused) {
		return;
	} else if (_qts < 0
		&& qts > 0
		&& _session->local().writeSecretChatsQts(qts)) {
		_qts = qts;
	}
}

void Instance::applyDifference(
		const QVector<MTPEncryptedMessage> &messages,
		int32 stateQts) {
	if (!updatesAllowed()) {
		return;
	}
	auto refused = QVector<MTPEncryptedMessage>();
	for (const auto &message : messages) {
		if (processMessage(
			message) == InboundAdmission::RetryStorage) {
			refused.push_back(message);
		}
	}
	if (!refused.empty()) {
		retainRefusedDifference(refused, stateQts);
		_inboundStorageRefused = true;
		scheduleDeletionRetry();
		return;
	}
	if (_inboundStorageRefused) {
		retainRefusedDifference({}, stateQts);
		scheduleDeletionRetry();
		return;
	}
	if (stateQts > 0 && stateQts > _qts && !advanceQts(stateQts)) {
		retainRefusedDifference({}, stateQts);
		_inboundStorageRefused = true;
		scheduleDeletionRetry();
		return;
	}
	while (!_pendingMessages.empty()
		&& _pendingMessages.begin()->first <= _qts) {
		_pendingMessages.erase(_pendingMessages.begin());
	}
	if (_pendingMessages.empty()) {
		_qtsGapTimer.cancel();
	}
}

void Instance::wipeSearchCaches() {
	for (const auto &[id, chat] : _chats) {
		chat->wipeSearchCache();
	}
}

void Instance::abortOnLostUpdates() {
	if (!updatesAllowed()) {
		_lostUpdatesWhileLocked = true;
		return;
	}
	LOG(("SecretChats Error: difference too long, discarding %1 chats."
		).arg(_chats.size()));
	for (const auto &[id, chat] : _chats) {
		chat->abortLostUpdates();
	}
	_pendingMessages.clear();
	_qtsGapTimer.cancel();
	_qts = -1;
	_ackedQts = -1;
	if (!_session->local().writeSecretChatsQts(-1)) {
		_locked = true;
		_lockStateChanges.fire({});
	}
}

bool Instance::saveState(ChatState &state) {
	auto snapshot = SerializeState(state);
	auto keys = SerializeStateKeys(state);
	const auto wipe = gsl::finally([&] {
		WipeAndClear(snapshot);
		WipeAndClear(keys);
	});
	return _session->local().writeSecretChatSession(
		SecretChatIdOf(state),
		snapshot,
		keys);
}

std::vector<QByteArray> Instance::loadHeads(SecretChatId id) {
	return _session->local().readSecretChatHeads(id);
}

bool Instance::writeHead(
		SecretChatId id,
		int64 msgId,
		const QByteArray &head) {
	return _session->local().writeSecretChatHead(id, msgId, head);
}

auto Instance::writeHistoryPayload(
	SecretChatId id,
	int64 msgId,
	const QByteArray &payload,
	bool update)
-> std::optional<Storage::details::SecretChatLogLocation> {
	return _session->local().writeSecretChatHistoryPayload(
		id,
		msgId,
		payload,
		update);
}

std::vector<QByteArray> Instance::loadHistoryPayloads(
		SecretChatId id,
		const std::vector<std::pair<
			int64,
		Storage::details::SecretChatLogLocation>> &requests) {
	return _session->local().readSecretChatHistoryPayloads(id, requests);
}

bool Instance::removeHistoryRecords(
		SecretChatId id,
		const std::vector<int64> &msgIds) {
	return _session->local().removeSecretChatHistoryRecords(id, msgIds);
}

bool Instance::clearHistory(SecretChatId id) {
	return _session->local().clearSecretChatHistory(id);
}

bool Instance::writeSearchSlot(
		SecretChatId id,
		int64 msgId,
		const QByteArray &slot) {
	return _session->local().writeSecretChatSearchSlot(id, msgId, slot);
}

std::vector<char> Instance::writeSearchSlots(
		SecretChatId id,
		const std::vector<SearchSlot> &slots) {
	auto converted
		= std::vector<Storage::Account::SecretChatSearchSlot>();
	converted.reserve(slots.size());
	for (const auto &slot : slots) {
		converted.push_back({
			.msgId = slot.msgId,
			.slot = slot.slot,
		});
	}
	const auto wipe = gsl::finally([&] {
		for (auto &entry : converted) {
			WipeAndClear(entry.slot);
		}
	});
	return _session->local().writeSecretChatSearchSlots(id, converted);
}

auto Instance::readSearchEntries(
	SecretChatId id,
	SearchLoadStats *stats)
-> std::vector<Storage::details::SecretChatLogEntry> {
	auto load = Storage::Account::SecretChatSearchLoad();
	auto result = _session->local().readSecretChatSearchEntries(
		id,
		stats ? &load : nullptr);
	if (stats) {
		stats->keys = load.keys;
		stats->replay = load.replay;
		stats->entries = load.entries;
		stats->frames = load.frames;
		stats->records = load.records;
	}
	return result;
}

int Instance::openSearchSlots(
		SecretChatId id,
		const std::vector<
			Storage::details::SecretChatLogEntry> &entries,
		int from,
		int count,
		std::vector<SearchSlot> *result) {
	auto opened = std::vector<Storage::Account::SecretChatSearchSlot>();
	const auto consumed = _session->local().openSecretChatSearchSlots(
		id,
		entries,
		from,
		count,
		&opened);
	for (auto &entry : opened) {
		result->push_back({
			.msgId = entry.msgId,
			.slot = std::move(entry.slot),
		});
	}
	return consumed;
}

bool Instance::logOutbox(
		SecretChatId id,
		const Storage::details::SecretChatLogOp &op) {
	return _session->local().writeSecretChatOutbox(id, op);
}

Chat *Instance::chatByRawId(int32 rawId) const {
	const auto i = _chats.find(secretChatIdFromRawId(rawId));
	return (i != end(_chats)) ? i->second.get() : nullptr;
}

void Instance::wipeChatMedia(SecretChatId id) {
	_session->data().removeSecretChatMediaCache(id);
	auto files = std::vector<uint64>();
	for (const auto &[fileId, file] : _fileSecrets) {
		if (file.chatId == id) {
			files.push_back(fileId);
		}
	}
	for (const auto fileId : files) {
		releaseFileSecret(fileId);
	}
}

not_null<Chat*> Instance::emplaceChat(ChatState &&state) {
	const auto id = SecretChatIdOf(state);
	const auto i = _chats.emplace(
		id,
		std::make_unique<Chat>(this, std::move(state))).first;
	return i->second.get();
}

void Instance::withDhConfig(
		DhConfigUser done,
		Fn<void(const QString &)> fail) {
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
		_dhRequestId = 0;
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
				local.setSecretChatsDhVerified(hash);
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
			const auto waiters = base::take(_dhWaiters);
			for (const auto &[done, fail] : waiters) {
				fail(u"Bad DH config received."_q);
			}
			return;
		}

		Assert(!_dhWaiters.empty());
		const auto [done, fail] = std::move(_dhWaiters.front());
		_dhWaiters.erase(_dhWaiters.begin());
		done(_dhConfig, random);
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

void Instance::acceptRequested(const MTPDencryptedChatRequested &data) {
	if (!updatesAllowed()) {
		return;
	}
	const auto rawId = data.vid().v;
	if (chatByRawId(rawId)) {
		return;
	} else if (UserId(data.vparticipant_id()) != _session->userId()) {
		LOG(
			("SecretChats Error: "
			"encryptedChatRequested %1 for another "
			"participant.").arg(
			rawId));
		return;
	} else if (UserId(data.vadmin_id()) == _session->userId()) {
		LOG(("SecretChats Error: "
			"encryptedChatRequested %1 from self.").arg(rawId));
		return;
	} else if (_session->api()
			   .authorizations()
			   .secretChatsDisabledHere()) {
		LOG(("SecretChats Info: declined request %1, accepting is "
			"disabled."
			).arg(rawId));
		discardWithTombstone(rawId, false);
		return;
	}
	const auto accessHash = data.vaccess_hash().v;
	const auto date = data.vdate().v;
	const auto adminId = UserId(data.vadmin_id());
	const auto folderId = data.vfolder_id().value_or_empty();
	const auto ga = data.vg_a().v;
	withDhConfig(
		[=](const DhConfig &config, bytes::const_span random) {
		if (chatByRawId(rawId)) {
			return;
		}
		auto modexp = MTP::CreateModExp(config.g, config.p, random);

		auto computed = MTP::CreateAuthKey(
			bytes::make_span(ga),
			modexp.randomPower,
			config.p);
		if (computed.empty()) {
			LOG(
				("SecretChats Error: "
					"bad g_a in request %1.").arg(
				rawId));
			return;
		}

		auto state = ChatState();
		state.rawId = rawId;
		state.accessHash = accessHash;
		state.userId = adminId.bare;
		state.state = State::Accepting;
		state.out = false;
		state.date = date;
		state.folderId = folderId;
		state.myLayer = SecretApi::details::kCurrentLayer;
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
		bytes::set_with_const(modexp.randomPower, gsl::byte());

		const auto chat = emplaceChat(std::move(state));
		chat->sendAccept();
	},
		[=](const QString &error) {
		LOG(("SecretChats Error: dhConfig for request %1 failed: %2"
			).arg(rawId).arg(error));
	});
}

InboundAdmission Instance::processMessage(
	const MTPEncryptedMessage &message) {
	const auto chatId = message.match([](const auto &data) {
		return data.vchat_id().v;
	});
	if (_testDropNext && _testDropNext == chatId) {
		_testDropNext = 0;
		LOG(("SecretChats Info: TEST dropped a message in chat %1."
			).arg(chatId));
		return InboundAdmission::Accepted;
	}
	const auto chat = chatByRawId(chatId);
	if (!chat) {
		if (ranges::contains(
				_session->local().secretChatsIds(),
				secretChatIdFromRawId(chatId))) {
			LOG((
				"SecretChats Error: message for stored but "
				"unloaded chat %1, "
				"holding.")
				.arg(chatId));
			return InboundAdmission::RetryStorage;
		}
		LOG(("SecretChats Info: message for unknown chat %1, "
			"dropping."
			).arg(chatId));
		return InboundAdmission::Accepted;
	}
	return message.match(
		[&](const MTPDencryptedMessage &data) {
		const auto file = data.vfile().match([](
				const MTPDencryptedFile &data) {
			return EnvelopeFile{
				.id = data.vid().v,
				.accessHash = uint64(data.vaccess_hash().v),
				.size = int64(data.vsize().v),
				.dcId = data.vdc_id().v,
				.fingerprint = data.vkey_fingerprint().v,
			};
		}, [](const MTPDencryptedFileEmpty &) {
			return EnvelopeFile();
		});
		return chat->handleEncrypted(
			qba(data.vbytes()),
			data.vdate().v,
			file);
	},
		[&](const MTPDencryptedMessageService &data) {
		return chat->handleEncrypted(
			qba(
			data.vbytes()),
			data.vdate().v,
			{});
	});
}

bool Instance::advanceQts(int32 qts) {
	if (!_session->local().writeSecretChatsQts(qts)) {
		return false;
	}
	_qts = qts;
	if (!_receivedQueueTimer.isActive()) {
		_receivedQueueTimer.callOnce(kReceivedQueueDelay);
	}
	return true;
}

void Instance::checkQtsGap() {
	if (_inboundStorageRefused) {
		_session->updates().getDifference();
		return;
	}
	if (_pendingMessages.empty()) {
		return;
	}
	_pendingMessages.clear();
	_session->updates().getDifference();
}

void Instance::sendReceivedQueue() {
	if (_qts < 0 || _qts == _ackedQts) {
		return;
	}
	_ackedQts = _qts;
	_session->api().request(
		MTPmessages_ReceivedQueue(
			MTP_int(_qts)
		)).send();
}

} // namespace SecretChats
