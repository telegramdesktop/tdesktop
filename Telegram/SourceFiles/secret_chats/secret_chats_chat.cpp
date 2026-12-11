/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "secret_chats/secret_chats_chat.h"

#include "api/api_common.h"
#include "api/api_updates.h"
#include "apiwrap.h"
#include "base/call_delayed.h"
#include "base/random.h"
#include "base/unixtime.h"
#include "data/notify/data_notify_settings.h"
#include "data/data_changes.h"
#include "data/data_chat_filters.h"
#include "data/data_document.h"
#include "data/data_document_media.h"
#include "data/data_folder.h"
#include "data/data_media_types.h"
#include "data/data_photo.h"
#include "data/data_photo_media.h"
#include "data/data_secret_chat.h"
#include "data/data_send_action.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "history/view/history_view_element.h"
#include "history/history.h"
#include "history/history_item.h"
#include "history/history_item_components.h"
#include "history/history_item_helpers.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "mtproto/mtproto_dh_utils.h"
#include "secret_chats/secret_chats_chat_helpers.h"
#include "secret_chats/secret_chats_encryption.h"
#include "secret_chats/secret_chats_entities.h"
#include "secret_chats/secret_chats_instance.h"
#include "secret_chats/secret_chats_lifetime.h"
#include "secret_chats/secret_chats_media.h"
#include "secret_chats/secret_chats_outbox_revoke.h"
#include "secret_chats/secret_chats_search_text.h"
#include "secret_chats/secret_chats_tl_view.h"
#include "secret_scheme.h"
#include "storage/details/storage_secret_chat_records.h"
#include "storage/file_upload.h"
#include "storage/storage_account.h"
#include "ui/text/format_values.h"


namespace SecretChats {

using AbortKeyAction = SecretApi::MTPDdecryptedMessageActionAbortKey;
using AcceptKeyAction = SecretApi::MTPDdecryptedMessageActionAcceptKey;
using CommitKeyAction = SecretApi::MTPDdecryptedMessageActionCommitKey;
using NotifyLayerAction = SecretApi::MTPDdecryptedMessageActionNotifyLayer;
using RequestKeyAction = SecretApi::MTPDdecryptedMessageActionRequestKey;

namespace {

[[nodiscard]] bool IsResendPlaceholder(
		const SecretApi::MTPDecryptedMessage &message) {
	using namespace SecretApi;
	if (message.type() != mtpc_decryptedMessageService) {
		return false;
	}
	const auto &service = message.c_decryptedMessageService();
	const auto &action = service.vaction();
	if (action.type() != mtpc_decryptedMessageActionDeleteMessages) {
		return false;
	}
	const auto &ids = action.c_decryptedMessageActionDeleteMessages()
		.vrandom_ids().v;
	return ids.size() == 1 && ids.front().v == service.vrandom_id().v;
}

using ChatHelpers::BuildWrapper;
using ChatHelpers::RecordEntities;


constexpr auto kWrapperRandomBytes = 15;
constexpr auto kSeenRandomIdsLimit = 8192;
constexpr auto kMaxInboundTextLength = 64 * 1024;
constexpr auto kPeerReportsOpenMaxTtl = 60;

constexpr auto kMinTtlCheckDelay = crl::time(1000);
constexpr auto kMaxTtlCheckDelay = crl::time(24 * 60 * 60 * 1000);


constexpr auto kResendWindow = crl::time(60 * 1000);
constexpr auto kResendServedPerWindow = 4096;

[[nodiscard]] crl::time TtlCheckDelay(TimeId destroyAt, TimeId now) {
	const auto left = (crl::time(destroyAt) - crl::time(now)) * 1000;
	return std::clamp(left, kMinTtlCheckDelay, kMaxTtlCheckDelay);
}

[[nodiscard]] MTPInputEncryptedFile InputEncryptedFile(
		const OutboxFile &file) {
	switch (file.kind) {
	case OutboxFileKind::Remote:
		return MTP_inputEncryptedFile(
			MTP_long(file.id),
			MTP_long(file.accessHash));
	case OutboxFileKind::Uploaded:
		return file.big
			? MTP_inputEncryptedFileBigUploaded(
				MTP_long(file.id),
				MTP_int(file.parts),
				MTP_int(file.fingerprint))
			: MTP_inputEncryptedFileUploaded(
				MTP_long(file.id),
				MTP_int(file.parts),
				MTP_string(),
				MTP_int(file.fingerprint));
	case OutboxFileKind::None:
		break;
	}
	return MTP_inputEncryptedFileEmpty();
}

[[nodiscard]] std::optional<QByteArray> ExtractPendingObject(
		const QByteArray &layer) {
	if (layer.size() % int(sizeof(mtpPrime))) {
		return std::nullopt;
	}
	const auto primes = PrimesView(layer);
	auto from = primes.data();
	const auto end = from + primes.size();
	auto wrapper = SecretApi::MTPDecryptedMessageLayer();
	if (!wrapper.read(from, end)) {
		return std::nullopt;
	}
	auto serialized = mtpBuffer();
	wrapper.c_decryptedMessageLayer().vmessage().write(serialized);
	const auto wipe = gsl::finally([&] {
		bytes::set_with_const(
			bytes::make_span(serialized),
			gsl::byte());
	});
	return QByteArray(
		reinterpret_cast<const char*>(serialized.constData()),
		serialized.size() * sizeof(mtpPrime));
}

[[nodiscard]] std::optional<StoredNotifySound> StoredSound(
		const std::optional<Data::NotifySound> &sound) {
	if (!sound) {
		return std::nullopt;
	}
	return StoredNotifySound{
		.title = sound->title,
		.data = sound->data,
		.id = sound->id,
		.none = sound->none,
	};
}

[[nodiscard]] std::optional<Data::NotifySound> AppSound(
		const std::optional<StoredNotifySound> &sound) {
	if (!sound) {
		return std::nullopt;
	}
	return Data::NotifySound{
		.title = sound->title,
		.data = sound->data,
		.id = sound->id,
		.none = sound->none,
	};
}

} // namespace

namespace ChatHelpers {

QByteArray BuildWrapper(
		ChatState &state,
		int xIn,
		const SecretApi::MTPDecryptedMessage &message) {
	const auto inSeqNo = 2 * state.inSeqNo + xIn;
	const auto outSeqNo = 2 * state.outSeqNo + (1 - xIn);
	++state.outSeqNo;
	return BuildWrapper(state.hisLayer, inSeqNo, outSeqNo, message);
}

QByteArray BuildWrapper(
		int layer,
		int inSeqNo,
		int outSeqNo,
		const SecretApi::MTPDecryptedMessage &message) {
	auto randomBytes = QByteArray(kWrapperRandomBytes, Qt::Uninitialized);
	base::RandomFill(randomBytes.data(), randomBytes.size());
	const auto supported = std::clamp(
		layer,
		73,
		int(SecretApi::details::kCurrentLayer));
	const auto wrapped = SecretApi::MTPDecryptedMessageLayer(
		SecretApi::MTP_decryptedMessageLayer(
			MTP_bytes(randomBytes),
			MTP_int(supported),
			MTP_int(inSeqNo),
			MTP_int(outSeqNo),
			message));
	auto serialized = mtpBuffer();
	wrapped.write(serialized);
	return QByteArray(
		reinterpret_cast<const char*>(serialized.constData()),
		serialized.size() * sizeof(mtpPrime));
}

EntitiesInText RecordEntities(
		not_null<Main::Session*> session,
		const HistoryRecord &record,
		const QString &text) {
	const auto wire = ParseEntities(record.entitiesTl);
	return record.out
		? EntitiesFromSecret(session, wire)
		: InboundEntities(session, text, wire);
}

} // namespace ChatHelpers

Chat::Chat(not_null<Instance*> owner, ChatState &&state)
: _owner(owner)
, _api(&owner->session().api().instance())
, _state(std::move(state)) {
	_ttlTimer.setCallback([=] { destroyExpiredRecords(); });
	const auto data = &session().data();
	const auto user = data->user(UserId(_state.userId));
	if (!user->isMinimalLoaded()) {
		if (_state.userAccessHash && !user->accessHash()) {
			user->setAccessHash(_state.userAccessHash);
		}
		if (!_state.userFirstName.isEmpty()
			|| !_state.userLastName.isEmpty()) {
			user->setName(
				_state.userFirstName,
				_state.userLastName,
				QString(),
				QString());
		} else {
			LOG(("SecretChats Info: user %1 of chat %2 is not "
				"loaded yet."
				).arg(
					_state.userId
				).arg(_state.rawId));
		}
	}
	_peer = data->secretChat(id());
	_peer->setUser(user);
	syncPeer();
	restoreNotifySettings();
	registerChatListEntry();
	loadHistoryRecords();
	materializeStartupItems();
	scheduleTtlCheck();
	captureUserSnapshot();
	if (data->chatsListLoaded()) {
		ensureUserLoaded();
	}

	data->itemRemoved(
	) | rpl::filter([=](not_null<const HistoryItem*> item) {
		return (item->history()->peer == _peer);
	}) | rpl::on_next([=](not_null<const HistoryItem*> item) {
		dropRecordOfRemovedItem(item->id.bare);
	}, _lifetime);

	session().changes().peerUpdates(
		user,
		Data::PeerUpdate::Flag::Name
	) | rpl::on_next([=] {
		captureUserSnapshot();
		notifyNameChanged();
		refreshServiceMessages();
	}, _lifetime);

	session().changes().peerUpdates(
		_peer,
		Data::PeerUpdate::Flag::Notifications
	) | rpl::on_next([=] { captureNotifySettings(); }, _lifetime);

	session().changes().historyUpdates(
		session().data().history(_peer->id),
		Data::HistoryUpdate::Flag::Folder
			| Data::HistoryUpdate::Flag::IsPinned
	) | rpl::on_next([=](const Data::HistoryUpdate &update) {
		if (update.flags & Data::HistoryUpdate::Flag::Folder) {
			captureFolder();
		}
		if (update.flags & Data::HistoryUpdate::Flag::IsPinned) {
			capturePinned();
			captureFilterPins();
		}
	}, _lifetime);

	session().data().chatsFilters().changed(
	) | rpl::on_next([=] { restoreFilterPins(); }, _lifetime);
}

void Chat::notifyNameChanged() {
	session().changes().peerUpdated(_peer, Data::PeerUpdate::Flag::Name);
}

void Chat::ensureUserLoaded() {
	const auto user = this->user();
	if (!user->isFullLoaded() && user->accessHash()) {
		user->updateFull();
	}
}

void Chat::captureUserSnapshot() {
	const auto user = this->user();
	if (!user->isMinimalLoaded()) {
		return;
	}
	const auto accessHash = user->accessHash();
	const auto hashChanged = accessHash
		&& (_state.userAccessHash != accessHash);
	if (!hashChanged
		&& _state.userFirstName == user->firstName
		&& _state.userLastName == user->lastName) {
		return;
	}
	if (hashChanged) {
		_state.userAccessHash = accessHash;
	}
	_state.userFirstName = user->firstName;
	_state.userLastName = user->lastName;
	persist();
}

void Chat::captureNotifySettings() {
	const auto &notify = _peer->notify();
	if (notify.settingsUnknown()) {
		return;
	}
	const auto muteUntil = notify.muteUntil();
	const auto sound = notify.sound();
	if (_state.notifyKnown
		&& _state.notifyMuteUntil == muteUntil
		&& _state.notifySound == StoredSound(sound)) {
		return;
	}
	_state.notifyKnown = true;
	_state.notifyMuteUntil = muteUntil;
	_state.notifySound = StoredSound(sound);
	persist();
}

void Chat::captureFolder() {
	const auto history = session().data().history(_peer->id);
	const auto folderId = history->folder()
		? qint32(Data::Folder::kId)
		: qint32(0);
	if (_state.folderId == folderId) {
		return;
	}
	_state.folderId = folderId;
	persist();
}

void Chat::capturePinned() {
	const auto history = session().data().history(_peer->id);
	const auto pinned = history->isPinnedDialog(FilterId());
	if (_state.pinned == pinned) {
		return;
	}
	_state.pinned = pinned;
	persist();
}

void Chat::captureFilterPins() {
	if (!_filterPinsRestored) {
		return;
	}
	const auto history = session().data().history(_peer->id);
	auto filterPins = std::vector<FilterId>();
	for (const auto &filter : session().data().chatsFilters().list()) {
		if (filter.id() && history->isPinnedDialog(filter.id())) {
			filterPins.push_back(filter.id());
		}
	}
	if (_state.filterPins == filterPins) {
		return;
	}
	_state.filterPins = std::move(filterPins);
	persist();
}

void Chat::restoreFilterPins() {
	auto &data = session().data();
	auto &filters = data.chatsFilters();
	if (_filterPinsRestored
		|| !filters.loaded()
		|| !data.chatsListLoaded()) {
		return;
	}
	const auto history = data.history(_peer->id);
	const auto saved = _state.filterPins;
	for (const auto filterId : saved) {
		const auto exists = ranges::contains(
			filters.list(),
			filterId,
			&Data::ChatFilter::id);
		if (exists && !history->isPinnedDialog(filterId)) {
			data.setChatPinned(history, filterId, true);
			filters.applyUpdatedPinned(
				filterId,
				data.pinnedChatsOrder(filterId));
		}
	}
	_filterPinsRestored = true;
	captureFilterPins();
}

void Chat::restoreNotifySettings() {
	if (!_state.notifyKnown) {
		return;
	}
	using Flag = MTPDpeerNotifySettings::Flag;
	const auto flags
		= (_state.notifyMuteUntil ? Flag::f_mute_until : Flag(
		0))
		| (_state.notifySound ? Flag::f_other_sound : Flag(0));
	session().data().notifySettings().apply(
		_peer,
		MTP_peerNotifySettings(
		MTP_flags(flags),
		MTPBool(),
		MTPBool(),
		MTP_int(_state.notifyMuteUntil.value_or(0)),
		MTPNotificationSound(),
		MTPNotificationSound(),
		Data::SerializeSound(AppSound(_state.notifySound)),
		MTPBool(),
		MTPBool(),
		MTPNotificationSound(),
		MTPNotificationSound(),
		MTPNotificationSound()));
}

void Chat::eraseRecordAt(int index) {
	if (index < 0 || index >= int(_history.size())) {
		return;
	}
	_history.erase(begin(_history) + index);
	if (_windowLo < 0) {
		return;
	}
	if (index < _windowLo) {
		--_windowLo;
		--_windowHi;
	} else if (index <= _windowHi) {
		--_windowHi;
		if (_windowHi < _windowLo) {
			_windowLo = _windowHi = -1;
		}
	}
}

void Chat::dropRecordOfRemovedItem(int64 msgId) {
	if (_dematerializing) {
		return;
	}
	forgetPendingUpload(msgId);
	const auto i = ranges::find(_history, msgId, &HistoryRecord::msgId);
	if (i != end(_history)
		&& i->destroyAt > 0
		&& ExpiredAt(i->destroyAt, base::unixtime::now())
		&& base::unixtime::now() >= _ttlRefusalRetryAt) {
		_ttlTimer.callOnce(0);
	}
}

Chat::~Chat() {
	WipeState(_state);
	wipePendingUploads();
	for (auto &record : _history) {
		WipeRecord(record);
	}
	invalidateSearchCache();
}

not_null<UserData*> Chat::user() const {
	return _peer->user();
}

Main::Session &Chat::session() const {
	return _owner->session();
}

not_null<History*> Chat::history() const {
	return session().data().history(_peer->id);
}

MTPInputEncryptedChat Chat::inputChat() const {
	return MTP_inputEncryptedChat(
		MTP_int(_state.rawId),
		MTP_long(_state.accessHash));
}

uint64 Chat::allocateRandomId() const {
	while (true) {
		const auto result = base::RandomValue<uint64>();
		const auto used = ranges::contains(
			_state.outbox,
			result,
			&OutboxOp::randomId);
		if (result && !used) {
			return result;
		}
	}
}

void Chat::resume() {
	const auto retry = [&] {
		base::call_delayed(
			1000,
			[weak = base::make_weak(this)] {
				if (!weak) {
					return;
				}
				const auto state = weak->_state.state;
				if (state == State::Ready) {
					weak->resume();
				}
			});
	};
	switch (_state.state) {
	case State::Requesting: sendRequest(); break;
	case State::Waiting: break;
	case State::Accepting: sendAccept(); break;
	case State::Ready:
		if (_state.rekeyState == RekeyState::Committing) {
			if (!commitProtocolState([&] {
				finishRekeyCommit();
				return true;
			})) {
				retry();
				return;
			}
		} else if (_state.rekeyState == RekeyState::Accepting) {
			continueRekeyAccept();
		}
		checkStillExists();
		resendUnsent();
		drainPendingInbound();
		maybeRekey();
		break;
	case State::Closed:
		if (_state.discardPending) {
			sendDiscard();
		}
		break;
	}
}

void Chat::sendRequest() {
	Expects(_state.state == State::Requesting);

	_api.request(
		MTPmessages_RequestEncryption(
			user()->inputUser(),
			MTP_int(_state.rawId),
			MTP_bytes(_state.gaOrB)
		)).done(
			[weak = base::make_weak(this)](const MTPEncryptedChat &result) {
				if (!weak) {
					return;
				}
				weak->apply(result);
			}).fail([weak = base::make_weak(this)](const MTP::Error &error) {
		if (!weak) {
			return;
		}
		LOG(("SecretChats Error: requestEncryption for %1 failed: %2."
			).arg(
				weak->_state.rawId)
			.arg(error.type()));

		if (weak->_state.state == State::Requesting
			|| weak->_state.state == State::Waiting) {
			weak->_state.state = State::Closed;
			weak->clearHandshake();
			weak->persist();
			weak->syncPeer();
		}
	}).send();
}

void Chat::sendAccept() {
	Expects(_state.state == State::Accepting);
	Expects(_state.key.size() == kKeySize);

	if (!persist()) {
		base::call_delayed(
			1000,
			[weak = base::make_weak(this)] {
			if (weak && weak->_state.state == State::Accepting) {
				weak->sendAccept();
			}
		});
		return;
	}

	_api.request(
		MTPmessages_AcceptEncryption(
			MTP_inputEncryptedChat(
				MTP_int(_state.rawId),
				MTP_long(_state.accessHash)),
			MTP_bytes(_state.gaOrB),
			MTP_long(_state.keyFingerprint)
		)).done(
			[weak = base::make_weak(this)](const MTPEncryptedChat &result) {
				if (!weak) {
					return;
				}
				weak->apply(result);
			}).fail([weak = base::make_weak(this)](const MTP::Error &error) {
		if (!weak) {
			return;
		}
		if (error.type() == u"ENCRYPTION_ALREADY_ACCEPTED"_q) {
			if (weak->_state.state == State::Accepting) {
				weak->becomeReady();
			}
		} else {
			LOG(("SecretChats Error: acceptEncryption "
				"for %1 failed: %2."
				).arg(
					weak->_state.rawId)
				.arg(error.type()));
			if (weak->_state.state == State::Accepting) {
				weak->_state.state = State::Closed;
				weak->clearHandshake();
				weak->persist();
				weak->syncPeer();
			}
		}
	}).send();
}

void Chat::apply(const MTPEncryptedChat &chat) {
	chat.match([&](const MTPDencryptedChatWaiting &data) {
		applyWaiting(data);
	}, [&](const MTPDencryptedChat &data) {
		applyReady(data);
	}, [&](const MTPDencryptedChatDiscarded &data) {
		if (data.vid().v == rawId()) {
			applyDiscarded(data.is_history_deleted());
		}
	}, [&](const MTPDencryptedChatRequested &data) {
		LOG(("SecretChats Error: "
			"got encryptedChatRequested for existing chat %1."
			).arg(_state.rawId));
	}, [&](const MTPDencryptedChatEmpty &data) {
	});
}

void Chat::applyWaiting(const MTPDencryptedChatWaiting &data) {
	if (_state.state != State::Requesting
		&& _state.state != State::Waiting) {
		return;
	}
	_state.accessHash = data.vaccess_hash().v;
	_state.date = data.vdate().v;
	_state.state = State::Waiting;
	persist();
	syncPeer();
}

void Chat::applyReady(const MTPDencryptedChat &data) {
	if (_state.state == State::Closed) {
		return;
	} else if (_state.state == State::Ready) {
		if (!_state.inSeqNo
			&& _state.keyFingerprint != uint64(
				data.vkey_fingerprint().v)) {
			failAndDiscard(
				u"Committed key fingerprint mismatch."_q);
		}
		return;
	}
	_state.accessHash = data.vaccess_hash().v;
	if (_state.out) {
		const auto gb = bytes::make_span(data.vg_a_or_b().v);
		auto computed = MTP::CreateAuthKey(
			gb,
			bytes::make_span(_state.exponent),
			bytes::make_span(_state.dhPrime));
		if (computed.empty()) {
			failAndDiscard(u"Bad g_b in encryptedChat."_q);
			return;
		}
		_state.key = LeftPaddedKey(std::move(computed));
		_state.keyFingerprint = KeyFingerprint(
			bytes::make_span(_state.key));
	}
	if (_state.keyFingerprint != uint64(data.vkey_fingerprint().v)) {
		failAndDiscard(u"Key fingerprint mismatch."_q);
		return;
	}
	becomeReady();
}

void Chat::becomeReady() {
	Expects(_state.key.size() == kKeySize);

	_state.state = State::Ready;
	_state.keyHash = KeyVisualizationHash(bytes::make_span(_state.key));
	_state.keyCreatedAt = base::unixtime::now();
	_state.keyOutCount = 0;
	_state.keyInCount = 0;
	clearHandshake();
	const auto saved = persist();
	syncPeer();

	LOG(("SecretChats Info: chat %1 is ready, key fingerprint %2."
		).arg(
			_state.rawId
		).arg(_state.keyFingerprint));

	if (!saved) {
		LOG(("SecretChats Error: chat %1 stays silent: its ready "
			"state did "
			"not reach the disk.").arg(_state.rawId));
	} else {
		sendNotifyLayer();
	}
	_owner->scheduleDeferredInboundReplay(id());
}

void Chat::sendNotifyLayer() {
	sendServiceAction(
		SecretApi::MTP_decryptedMessageActionNotifyLayer(
			MTP_int(SecretApi::details::kCurrentLayer)));
}

void Chat::sendText(const TextWithEntities &text, MsgId replyTo) {
	Expects(_state.state == State::Ready);

	const auto randomId = allocateRandomId();
	const auto msgId = ++_state.lastMsgId;
	const auto replyToRandomId = replyRandomIdFor(replyTo);
	const auto entities = EntitiesToSecret(text.entities, entityLayer());
	auto record = HistoryRecord{
		.msgId = msgId,
		.randomId = randomId,
		.out = true,
		.ttl = _state.ttl,
		.date = base::unixtime::now(),
		.text = text.text,
		.entitiesTl = SerializeEntities(entities),
		.replyToRandomId = replyToRandomId,
	};

	using Flag = SecretApi::MTPDdecryptedMessage::Flag;
	const auto message = SecretApi::MTP_decryptedMessage(
		MTP_flags(
			(entities.isEmpty() ? Flag(0) : Flag::f_entities)
			| (replyToRandomId
				? Flag::f_reply_to_random_id
				: Flag(
				0))),
		MTP_long(randomId),
		MTP_int(_state.ttl),
		MTP_string(text.text),
		SecretApi::MTPDecryptedMessageMedia(),
		MTP_vector<SecretApi::MTPMessageEntity>(entities),
		MTPstring(),
		MTP_long(replyToRandomId),
		MTPlong());
	const auto seq = _state.outSeqNo;
	auto wrapper = BuildWrapper(_state, xIn(), message);
	enqueueAndSend(
		{
			.seq = seq,
			.randomId = randomId,
			.msgId = msgId,
			.wrapper = std::move(wrapper),
		},
		&record,
		[&](HistoryRecord &stored) { showTextMessage(stored); });
}

void Chat::sendSticker(
		not_null<DocumentData*> document,
		const SecretApi::MTPDecryptedMessageMedia &media,
		MsgId replyTo) {
	Expects(_state.state == State::Ready);

	const auto randomId = allocateRandomId();
	const auto msgId = ++_state.lastMsgId;
	const auto date = base::unixtime::now();
	const auto replyToRandomId = replyRandomIdFor(replyTo);
	auto record = HistoryRecord{
		.msgId = msgId,
		.randomId = randomId,
		.out = true,
		.ttl = _state.ttl,
		.date = date,
		.mediaTl = SerializeMedia(media, document->fileReference()),
		.replyToRandomId = replyToRandomId,
	};

	using Flag = SecretApi::MTPDdecryptedMessage::Flag;
	const auto message = SecretApi::MTP_decryptedMessage(
		MTP_flags(
			Flag::f_media
			| (replyToRandomId
				? Flag::f_reply_to_random_id
				: Flag(
				0))),
		MTP_long(randomId),
		MTP_int(_state.ttl),
		MTP_string(),
		media,
		MTPVector<SecretApi::MTPMessageEntity>(),
		MTPstring(),
		MTP_long(replyToRandomId),
		MTPlong());
	const auto seq = _state.outSeqNo;
	auto wrapper = BuildWrapper(_state, xIn(), message);
	enqueueAndSend(
		{
			.seq = seq,
			.randomId = randomId,
			.msgId = msgId,
			.wrapper = std::move(wrapper),
		},
		&record,
		[&](HistoryRecord &stored) {
		addLocalFileItem(
			stored,
			tr::marked(),
			MaterializedMedia{ .document = document });
		if (arrivalWindowed()) {
			registerArrivedIndex(int(_history.size()) - 1);
		}
	});
}

bool Chat::sendServiceAction(
		const SecretApi::MTPDecryptedMessageAction &action,
		HistoryRecord *record,
		Fn<bool()> storeChanges) {
	Expects(_state.state == State::Ready);
	const auto randomId = allocateRandomId();
	if (record) {
		record->randomId = randomId;
	}
	const auto message = SecretApi::MTP_decryptedMessageService(
		MTP_long(randomId),
		action);
	const auto seq = _state.outSeqNo;
	auto wrapper = BuildWrapper(_state, xIn(), message);
	return enqueueAndSend(
		{
			.seq = seq,
			.randomId = randomId,
			.service = true,
			.wrapper = std::move(wrapper),
		},
		record,
		[&](HistoryRecord &stored) { showServiceRecord(stored); },
		std::move(storeChanges));
}

void Chat::setTTL(int32 ttl) {
	if (_state.state != State::Ready || ttl < 0) {
		return;
	}
	ttl = std::min(ttl, kMaxTtl);
	if (_state.ttl == ttl) {
		return;
	}
	const auto previous = std::exchange(_state.ttl, ttl);
	auto record = HistoryRecord{
		.msgId = ++_state.lastMsgId,
		.out = true,
		.ttlChange = true,
		.ttl = ttl,
		.date = base::unixtime::now(),
	};
	if (!sendServiceAction(
		SecretApi::MTP_decryptedMessageActionSetMessageTTL(
			MTP_int(ttl)),
		&record)) {
		_state.ttl = previous;
		--_state.lastMsgId;
	}
}

void Chat::showServiceRecord(const HistoryRecord &record) {
	if (record.ttlChange) {
		syncPeer();
	}
	if (arrivalWindowed()) {
		materializeArrived(int(_history.size()) - 1);
	} else if (record.ttlChange) {
		showTtlChangeMessage(
			record.msgId,
			record.out,
			record.ttl,
			record.date);
	} else {
		showScreenshotMessage(record.msgId, record.date);
	}
}

HistoryItem *Chat::createTtlChangeMessage(
		int64 msgId,
		bool out,
		int32 ttl,
		TimeId date) {
	return history()->makeMessage(
		{
			.id = MsgId(msgId),
			.flags = MessageFlag::Local | MessageFlag::HasFromId,
			.from = out ? session().userPeerId() : user()->id,
			.date = date,
		},
		PreparedServiceText{ { ttlChangeText(out, ttl) } }).get();
}

void Chat::showTtlChangeMessage(
		int64 msgId,
		bool out,
		int32 ttl,
		TimeId date) {
	history()->addNewLocalMessage(
		createTtlChangeMessage(
			msgId,
			out,
			ttl,
			date));
}

QString Chat::ttlChangeText(bool out, int32 ttl) const {
	return !ttl
		? (out
			? tr::lng_action_ttl_removed_you(tr::now)
			: tr::lng_action_ttl_removed(
				tr::now,
				lt_from,
				user()->name()))
		: (out
			? tr::lng_action_ttl_changed_you(
				tr::now,
				lt_duration,
				Ui::FormatTTL(ttl))
			: tr::lng_action_ttl_changed(
				tr::now,
				lt_from,
				user()->name(),
				lt_duration,
				Ui::FormatTTL(ttl)));
}

HistoryItem *Chat::createScreenshotMessage(int64 msgId, TimeId date) {
	return history()->makeMessage(
		{
			.id = MsgId(msgId),
			.flags = MessageFlag::Local | MessageFlag::HasFromId,
			.from = user()->id,
			.date = date,
		},
		PreparedServiceText{ { tr::lng_action_took_screenshot(
		tr::now,
		lt_from,
		user()->name()) } }).get();
}

void Chat::showScreenshotMessage(int64 msgId, TimeId date) {
	history()->addNewLocalMessage(createScreenshotMessage(msgId, date));
}

void Chat::refreshServiceMessages() {
	const auto data = &session().data();
	for (const auto &record : _history) {
		const auto refresh = record.screenshot
			|| (record.ttlChange && !record.out);
		if (!refresh) {
			continue;
		}
		const auto item = data->message(_peer, MsgId(record.msgId));
		if (item) {
			item->updateServiceText(
				PreparedServiceText{ { record.screenshot
				? tr::lng_action_took_screenshot(
					tr::now,
					lt_from,
					user()->name())
				: ttlChangeText(record.out, record.ttl) } });
		}
	}
}

bool Chat::flushHistory(bool revoke) {
	return clearHistory([&](Fn<bool()> clear) {
		return revoke && _state.state == State::Ready
			? sendServiceAction(
				SecretApi::MTP_decryptedMessageActionFlushHistory(),
				nullptr,
				std::move(clear))
			: session().local().secretChatTransaction(clear);
	});
}

void Chat::historyCleared() {
	cancelPendingUploads();
	invalidateSearchCache();
	_randomIdToMsgId.clear();
	for (auto &record : base::take(_history)) {
		scrubRecordMedia(record);
		if (const auto item = session().data().message(
				_peer->id,
				MsgId(record.msgId))) {
			item->destroy();
		}
		WipeRecord(record);
	}
	_lastSlice = {};
	_owner->wipeChatMedia(id());
	_windowLo = _windowHi = -1;
	if (const auto history = session().data().historyLoaded(_peer)) {
		history->clear(History::ClearType::ClearHistory);
		setupLocalEntry(history);
		history->updateChatListEntry();
	}
}

bool Chat::enqueueAndSend(
		OutboxOp &&op,
		HistoryRecord *record,
		Fn<void(HistoryRecord&)> show,
		Fn<bool()> storeChanges) {
	auto wire = Encrypt(
		bytes::make_span(_state.key),
		_state.keyFingerprint,
		bytes::make_span(op.wrapper),
		_state.out);
	WipeAndClear(op.wrapper);
	op.wrapper = std::move(wire);
	op.wireEncrypted = true;
	op.inSeqNo = _state.inSeqNo;
	++_state.keyOutCount;
	_state.outbox.push_back(std::move(op));
	const auto committed = session().local().secretChatTransaction([&] {
		return (!storeChanges || storeChanges())
			&& (!record || logAppend(*record))
			&& outboxLogAppend(_state.outbox.back())
			&& persist();
	});
	if (!committed) {
		if (record) {
			WipeRecord(*record);
		}
		dropUnsentOp();
		return false;
	}
	if (record) {
		if (!record->ttlChange && !record->screenshot) {
			rememberItem(record->randomId, record->msgId);
		}
		_history.push_back(std::move(*record));
		show(_history.back());
	}
	const auto randomId = _state.outbox.back().randomId;
	afterProtocolCommit([=] {
		if (const auto pending = opByRandomId(randomId); pending
			&& _state.state == State::Ready) {
			sendOp(*pending);
			maybeRekey();
		}
	});
	return true;
}

void Chat::dropUnsentOp() {
	auto &op = _state.outbox.back();
	const auto seq = op.seq;
	const auto msgId = op.msgId;
	WipeAndClear(op.wrapper);
	_state.outSeqNo = seq;
	_state.outbox.pop_back();
	--_state.keyOutCount;
	if (msgId) {
		forgetPendingUpload(msgId);
		dropSendingMedia(msgId);
	}
}

void Chat::sendOp(const OutboxOp &op) {
	if (!op.service && _pendingSendFailures.contains(op.randomId)) {
		return;
	}
	const auto wrapper = outboxWrapper(op);
	if (op.storedCiphertext && wrapper.isEmpty()) {
		deferResend(op.seq, op.seq, 1);
		return;
	}
	sendOpWithWrapper(op, wrapper);
}

void Chat::sendOpWithWrapper(const OutboxOp &op, const QByteArray &wrapper) {
	Expects(_state.state == State::Ready);
	Expects(_state.key.size() == kKeySize);

	const auto randomId = op.randomId;
	const auto data = op.wireEncrypted
		? wrapper
		: Encrypt(
			bytes::make_span(_state.key),
			_state.keyFingerprint,
			bytes::make_span(wrapper),
			_state.out);
	const auto finished = [=](mtpRequestId requestId) {
		const auto i = _sendRequests.find(randomId);
		if (i != end(_sendRequests)) {
			i->second.remove(requestId);
			if (i->second.empty()) {
				_sendRequests.erase(i);
			}
		}
	};
	const auto done = [=](
		const MTPmessages_SentEncryptedMessage &result, mtpRequestId id) {
		finished(id);
		result.match([&](const auto &data) {
			applySent(randomId, data.vdate().v);
		});
	};
	const auto fail = [=](const MTP::Error &error, mtpRequestId id) {
		finished(id);
		failSent(randomId, error);
	};

	const auto history = this->history();
	if (op.file.kind != OutboxFileKind::None) {
		const auto fileDone = [=](
			const MTPmessages_SentEncryptedMessage &result, mtpRequestId id) {
			finished(id);
			result.match(
				[&](const MTPDmessages_sentEncryptedFile
						&data) {
					applySentFile(
						randomId,
						data.vdate().v,
						data.vfile());
				},
				[&](const MTPDmessages_sentEncryptedMessage
						&data) {
					applySent(randomId, data.vdate().v);
				});
		};
		history->sendRequestId = _api.request(
			MTPmessages_SendEncryptedFile(
				MTP_flags(0),
				inputChat(),
				MTP_long(randomId),
				MTP_bytes(data),
				InputEncryptedFile(op.file))
		).done(fileDone).fail(fail).afterRequest(
			history->sendRequestId
		).send();
	} else {
		history->sendRequestId = op.service
			? _api.request(
				MTPmessages_SendEncryptedService(
					inputChat(),
					MTP_long(randomId),
					MTP_bytes(data)
				)).done(done).fail(fail).afterRequest(
				history->sendRequestId
			).send()
			: _api.request(MTPmessages_SendEncrypted(
				MTP_flags(MTPmessages_SendEncrypted::Flag(0)),
				inputChat(),
				MTP_long(randomId),
				MTP_bytes(data)
			)).done(done).fail(fail).afterRequest(
				history->sendRequestId
			).send();
	}
	_sendRequests[randomId].emplace(history->sendRequestId);
}

void Chat::resendUnsent() {
	for (const auto &op : _state.outbox) {
		if (!op.sent && !_sendRequests.contains(op.randomId)) {
			sendOp(op);
		}
	}
}

void Chat::applySent(uint64 randomId, TimeId date) {
	finishSent(randomId, std::nullopt);
}

void Chat::failUploadedFile(int64 msgId) {
	if (_pendingUploads.contains(msgId)) {
		forgetPendingUpload(msgId);
		dropSendingMedia(msgId);
	}
}

void Chat::forgetPendingUpload(int64 msgId) {
	if (const auto i = _pendingUploads.find(msgId)
		; i != end(_pendingUploads)) {
		WipeAndClear(i->second.mediaTl);
		WipeAndClear(i->second.entitiesTl);
		_pendingUploads.erase(i);
	}
}

void Chat::failSent(uint64 randomId, const MTP::Error &error) {
	LOG(("SecretChats Error: send %1 in chat %2 failed: %3."
		).arg(
			randomId
		).arg(
			_state.rawId
		).arg(error.type()));
	const auto op = opByRandomId(randomId);
	if (!op) {
		return;
	} else if (error.type() == u"ENCRYPTION_DECLINED"_q
		|| error.type() == u"CHAT_ID_INVALID"_q
		|| error.type() == u"ENCRYPTION_ID_INVALID"_q) {
		_owner->applyClosedRpcError(this);
		return;
	}

	const auto retries = ++_sendRetries[randomId];
	if (error.type() == u"MSG_WAIT_FAILED"_q && retries <= 5) {
		sendOp(*op);
		return;
	}
	failOutgoing(randomId);
}

OutboxOp *Chat::opByRandomId(uint64 randomId) {
	const auto i = ranges::find(
		_state.outbox,
		randomId,
		&OutboxOp::randomId);
	return (i != end(_state.outbox)) ? &*i : nullptr;
}

bool Chat::wipeOutbox() {
	const auto stored = _state.outbox.empty() || outboxLogClear();
	auto removed = std::vector<int64>();
	for (auto &op : _state.outbox) {
		if (op.msgId) {
			removed.push_back(op.msgId);
		}
		WipeAndClear(op.wrapper);
	}
	_state.outbox.clear();
	for (auto &[seq, pending] : _state.pendingInbound) {
		WipeAndClear(pending.object);
		WipeAndClear(pending.sealed);
	}
	_state.pendingInbound.clear();
	afterProtocolCommit(
		[this, removed = std::move(removed)] {
		for (const auto id : removed) {
			const auto item = session().data().message(
				_peer->id,
				MsgId(
				id));
			if (item && item->isSending()) {
				item->sendFailed();
			}
		}
		_sendRetries.clear();
		while (!_sendRequests.empty()) {
			cancelSendRequests(_sendRequests.begin()->first);
		}
		cancelPendingUploads();
	});
	return stored;
}

void Chat::cancelPendingUpload(int64 msgId) {
	if (_pendingUploads.contains(msgId)) {
		forgetPendingUpload(msgId);
		session().uploader().cancel({ _peer->id, MsgId(msgId) });
	}
}

void Chat::cancelPendingUploads() {
	for (auto &[msgId, pending] : base::take(_pendingUploads)) {
		WipeAndClear(pending.mediaTl);
		WipeAndClear(pending.entitiesTl);
		session().uploader().cancel({ _peer->id, MsgId(msgId) });
	}
}

void Chat::wipePendingUploads() {
	for (auto &[msgId, pending] : _pendingUploads) {
		WipeAndClear(pending.mediaTl);
		WipeAndClear(pending.entitiesTl);
	}
	_pendingUploads.clear();
}

void Chat::wipeSecrets() {
	wipeKeys();
	clearHandshake();
	_peer->setKeyHash({});
	wipeOutbox();
	for (auto &record : _history) {
		scrubRecordMedia(record);
		WipeRecord(record);
	}
	_history.clear();
	invalidateSearchCache();
}

InboundAdmission Chat::handleEncrypted(
		const QByteArray &data,
		TimeId date,
		const EnvelopeFile &file) {
	return processEnvelope(data, date, file);
}

InboundAdmission Chat::processEnvelope(
		const QByteArray &data,
		TimeId date,
		const EnvelopeFile &file) {
	if (_state.state == State::Closed) {
		return InboundAdmission::Accepted;
	} else if (_state.state != State::Ready) {
		return InboundAdmission::RetryStorage;
	} else if (data.size() < kEnvelopeSize + 16) {
		LOG(("SecretChats Error: too short envelope in chat %1."
			).arg(_state.rawId));
		return InboundAdmission::Accepted;
	}
	auto admission = InboundAdmission::Accepted;
	auto fingerprint = uint64();
	memcpy(&fingerprint, data.constData(), 8);
	const auto sealed = bytes::make_span(data).subspan(8);
	if (fingerprint == _state.keyFingerprint) {
		if (auto decrypted = tryDecrypt(_state.key, sealed)) {
			admission = handleDecrypted(
				base::take(decrypted->object),
				date,
				decrypted->version,
				file,
				fingerprint,
				sealed);
		}
	} else if (!_state.oldKey.isEmpty()
		&& fingerprint == _state.oldKeyFingerprint) {
		if (auto decrypted = tryDecrypt(_state.oldKey, sealed)) {
			admission = handleDecrypted(
				base::take(decrypted->object),
				date,
				decrypted->version,
				file,
				fingerprint,
				sealed);
		}
	} else if (_state.rekeyState == RekeyState::Accepted
		&& fingerprint == _state.rekeyKeyFingerprint) {
		if (auto decrypted = tryDecrypt(_state.rekeyKey, sealed)) {
			LOG(("SecretChats Info: "
				"peer uses the new key of rekey %1 in chat "
				"%2."
				).arg(
					_state.rekeyExchangeId
				).arg(_state.rawId));
			if (!commitProtocolState([&] {
				adoptRekeyKey();
				maybeSendNoop();
				return true;
			})) {
				return InboundAdmission::RetryStorage;
			}
			admission = handleDecrypted(
				base::take(decrypted->object),
				date,
				decrypted->version,
				file,
				fingerprint,
				sealed);
		}
	} else {
		LOG(
			("SecretChats Info: unknown key fingerprint in chat "
				"%1, deferred."
			).arg(_state.rawId));
		return InboundAdmission::UnknownKey;
	}
	return admission;
}

std::optional<Chat::Decrypted> Chat::tryDecrypt(
		const QByteArray &key,
		bytes::const_span sealed) const {
	const auto keySpan = bytes::make_span(key);
	const auto v2 = DecryptV2(keySpan, sealed, !_state.out);
	if (v2) {
		return Decrypted{ *v2, 2 };
	}
	const auto triedV1 = (v2.error() == DecryptError::BadMsgKey)
		&& (_state.mtprotoV2Watermark != 0);
	if (triedV1) {
		if (const auto v1 = DecryptV1(keySpan, sealed)) {
			return Decrypted{ *v1, 1 };
		}
	}
	LOG(("SecretChats Error: "
		"could not decrypt a message in chat %1 (v2 error %2%3)."
		).arg(
			_state.rawId
		).arg(
			int(v2.error())
		).arg(triedV1 ? u", v1 tried too"_q : QString()));
	return std::nullopt;
}

InboundAdmission Chat::handleDecrypted(
		QByteArray object,
		TimeId date,
		int version,
		const EnvelopeFile &file,
		uint64 keyFingerprint,
		bytes::const_span sealed) {
	const auto wipeObject = gsl::finally([&] { WipeAndClear(object); });
	Expects(object.size() % 4 == 0);

	const auto primes = PrimesView(object);
	const auto end = primes.data() + primes.size();

	if (object.size() >= 4
		&& *primes.data()
			== SecretApi::mtpc_decryptedMessageService8) {
		auto from = primes.data();
		auto bare = SecretApi::MTPDecryptedMessage();
		if (bare.read(
			from,
			end,
			SecretApi::mtpc_decryptedMessageService8)) {
			const auto &fields
				= bare.c_decryptedMessageService8();
			auto admission = InboundAdmission::Accepted;
			fields.vaction().match([&](
					const NotifyLayerAction
						&
					data) {
				admission = processInbound({
					.object = std::move(object),
					.keyFingerprint = keyFingerprint,
					.date = date,
					.seq = -1,
					.version = version,
				});
			},
				[&](const auto &) {
				LOG(
					("SecretChats Error: "
					"unexpected bare service action in "
					"chat %1."
					).arg(_state.rawId));
			});
			return admission;
		}
	}

	auto from = primes.data();
	auto wrapper = SecretApi::MTPDecryptedMessageLayer();
	if (!wrapper.read(from, end)) {
		LOG(
			("SecretChats Error: could not parse a message in "
				"chat %1."
			).arg(_state.rawId));
		sendNotifyLayer();
		return InboundAdmission::Accepted;
	}
	const auto &fields = wrapper.c_decryptedMessageLayer();
	const auto randomBytes = fields.vrandom_bytes().v.size();
	const auto layer = fields.vlayer().v;
	if (randomBytes < 15 || randomBytes > 255) {
		LOG(("SecretChats Error: bad random_bytes size %1 in chat %2."
			).arg(
				randomBytes
			).arg(_state.rawId));
		return InboundAdmission::Accepted;
	} else if (layer < 17) {
		LOG(("SecretChats Error: bad layer %1 in chat %2."
			).arg(
				layer
			).arg(_state.rawId));
		return InboundAdmission::Accepted;
	}

	const auto inSeqNo = fields.vin_seq_no().v;
	const auto outSeqNo = fields.vout_seq_no().v;
	if ((inSeqNo % 2) != (1 - xIn()) || (outSeqNo % 2) != xIn()) {
		return failAndDiscard(u"Bad seq_no parity."_q);
	} else if (inSeqNo < 0 || outSeqNo < 0) {
		return failAndDiscard(u"Negative seq_no."_q);
	}
	const auto outRaw = outSeqNo / 2;
	const auto placeholder = outRaw >= _state.inSeqNo
		&& outRaw <= _state.resendRequestedTill
		&& int64(inSeqNo) == int64(outSeqNo) + 1
		&& IsResendPlaceholder(fields.vmessage());
	const auto inRaw = placeholder ? _state.hisInSeqNo : inSeqNo / 2;
	if (outRaw < _state.inSeqNo) {
		DEBUG_LOG(("SecretChats Info: dropping old seq %1 in chat %2."
			).arg(
				outRaw
			).arg(_state.rawId));
		return InboundAdmission::Accepted;
	} else if (inRaw < _state.hisInSeqNo) {
		return failAndDiscard(u"in_seq_no is not monotonic."_q);
	} else if (inRaw > _state.outSeqNo) {
		return failAndDiscard(
			u"in_seq_no is bigger than my out count."_q);
	} else if (version == 1
		&& _state.mtprotoV2Watermark >= 0
		&& outRaw >= _state.mtprotoV2Watermark) {
		LOG(
			("SecretChats Error: 1.0 above the 2.0 watermark in "
				"chat %1."
			).arg(_state.rawId));
		return InboundAdmission::Accepted;
	}

	if (layer > _state.hisLayer) {
		_state.hisLayer = layer;
		syncPeer();
	}

	auto serialized = mtpBuffer();
	fields.vmessage().write(serialized);
	const auto wipeSerialized = gsl::finally(
		[&] {
		bytes::set_with_const(
			bytes::make_span(
			serialized),
			gsl::byte());
	});
	auto message = PendingInbound{
		.object = QByteArray(
			reinterpret_cast<const char*>(serialized.constData()),
			serialized.size() * sizeof(mtpPrime)),
		.sealed = QByteArray(
			reinterpret_cast<const char*>(sealed.data()),
			sealed.size()),
		.keyFingerprint = keyFingerprint,
		.date = date,
		.seq = outRaw,
		.ack = inRaw,
		.version = version,
		.file = file,
	};
	const auto wipeMessage = gsl::finally([&] {
		WipeAndClear(message.object);
	});
	if (outRaw > _state.inSeqNo) {
		if (_state.pendingInbound.size() >= 32
			&& !_state.pendingInbound.contains(outRaw)) {
			return failAndDiscard(u"Pending queue overflow."_q);
		}
		LOG(("SecretChats Info: gap %1..%2 in chat %3, queued."
			).arg(
				_state.inSeqNo
			).arg(
				outRaw
			).arg(_state.rawId));
		if (!maybeServeEarlyResend(message)) {
			return InboundAdmission::RetryStorage;
		} else if (_state.state == State::Closed) {
			return InboundAdmission::Accepted;
		}
		const auto requestTill = outRaw - 1;
		if (requestTill > _state.resendRequestedTill) {
			const auto from = std::max(
				_state.inSeqNo,
				_state.resendRequestedTill + 1);
			if (!requestResend(from, requestTill)) {
				return InboundAdmission::RetryStorage;
			}
			_state.resendRequestedTill = requestTill;
		}
		WipeAndClear(message.object);
		_state.pendingInbound[outRaw] = std::move(message);
		if (!persist()) {
			LOG(("SecretChats Error: gap envelope persistence "
				"refused."));
			return InboundAdmission::RetryStorage;
		}
		return InboundAdmission::Accepted;
	}
	const auto admission = processInbound(std::move(message));
	if (admission == InboundAdmission::Accepted) {
		drainPendingInbound();
	}
	return admission;
}

void Chat::drainPendingInbound() {
	while (!_state.pendingInbound.empty()
		&& _state.pendingInbound.begin()->first < _state.inSeqNo) {
		WipeAndClear(_state.pendingInbound.begin()->second.object);
		_state.pendingInbound.erase(_state.pendingInbound.begin());
	}
	while (!_state.pendingInbound.empty()
		&& _state.pendingInbound.begin()->first == _state.inSeqNo) {
		auto i = _state.pendingInbound.begin();
		auto next = i->second;
		if (!decryptPending(next)) {
			LOG(
				("SecretChats Error: could not decrypt "
					"queued message %1 "
				"in chat %2.").arg(
				i->first).arg(
				_state.rawId));
			return;
		}
		const auto seq = i->first;
		next.ack = std::max(next.ack, _state.hisInSeqNo);
		if (processInbound(std::move(next))
			== InboundAdmission::RetryStorage) {
			return;
		}
		_state.pendingInbound.erase(seq);
		persist();
	}
}

bool Chat::decryptPending(PendingInbound &message) const {
	if (message.object.isEmpty() && !message.sealed.isEmpty()) {
		const auto key = [&]() -> const QByteArray* {
			if (message.keyFingerprint == _state.keyFingerprint) {
				return &_state.key;
			} else if (!_state.oldKey.isEmpty()
				&& message.keyFingerprint
					== _state.oldKeyFingerprint) {
				return &_state.oldKey;
			} else if (_state.rekeyState == RekeyState::Accepted
				&& message.keyFingerprint
					== _state.rekeyKeyFingerprint) {
				return &_state.rekeyKey;
			}
			return nullptr;
		}();
		if (!key) {
			return false;
		}
		auto decrypted = tryDecrypt(
			*key,
			bytes::make_span(message.sealed));
		if (!decrypted) {
			return false;
		}
		const auto wipeDecrypted = gsl::finally([&] {
			WipeAndClear(decrypted->object);
		});
		auto object = ExtractPendingObject(decrypted->object);
		if (!object) {
			LOG(("SecretChats Error: could not parse a queued "
				"layer in "
				"chat %1.").arg(_state.rawId));
			return false;
		}
		message.object = std::move(*object);
		message.version = decrypted->version;
	}
	return !message.object.isEmpty();
}

InboundAdmission Chat::processInbound(PendingInbound &&message) {
	const auto wipeInbound = gsl::finally([&] {
		WipeAndClear(message.object);
	});
	if (!decryptPending(message)) {
		LOG(
			("SecretChats Error: could not decrypt a queued "
				"message in "
			"chat %1.").arg(_state.rawId));
		return InboundAdmission::Accepted;
	}
	if (message.seq >= 0) {
		Assert(message.seq == _state.inSeqNo);
		if (message.ack < _state.hisInSeqNo) {
			return failAndDiscard(
				u"in_seq_no decreased along the stream."_q);
		}
	}
	if (!applyInbound(message)) {
		LOG(
			("SecretChats Error: not accepting a message in chat "
				"%1: its "
			"record did not reach the disk.").arg(_state.rawId));
		return InboundAdmission::RetryStorage;
	}
	maybeRekey();
	return InboundAdmission::Accepted;
}

void Chat::injectViaBotForTest(
		const QString &botName,
		const QString &text,
		int32 ttl) {
	using Flag = SecretApi::MTPDdecryptedMessage::Flag;
	const auto message = SecretApi::MTPDecryptedMessage(
		SecretApi::MTP_decryptedMessage(
			MTP_flags(botName.isEmpty()
				? Flag(0)
				: Flag::f_via_bot_name),
			MTP_long(allocateRandomId()),
			MTP_int(ttl),
			MTP_string(text),
			SecretApi::MTPDecryptedMessageMedia(),
			MTPVector<SecretApi::MTPMessageEntity>(),
			MTP_string(botName),
			MTPlong(),
			MTPlong()));
	auto serialized = mtpBuffer();
	message.write(serialized);
	(void)applyInbound({
		.object = QByteArray(
			reinterpret_cast<const char*>(serialized.constData()),
			serialized.size() * sizeof(mtpPrime)),
		.date = base::unixtime::now(),
		.seq = -1,
	});
}

bool Chat::applyInbound(const PendingInbound &message) {
	const auto primes = PrimesView(message.object);
	auto from = primes.data();
	const auto end = from + primes.size();
	auto parsed = SecretApi::MTPDecryptedMessage();
	if (!parsed.read(from, end)) {
		LOG(("SecretChats Error: could not parse content in chat %1."
			).arg(_state.rawId));
		return commitInbound(message, nullptr);
	}
	auto applied = true;
	parsed.match([&](const SecretApi::MTPDdecryptedMessage &data) {
		applied = applyInboundMessage(
			message,
			data.vrandom_id().v,
			data.vttl().v,
			qs(data.vmessage()),
			data.ventities().value_or_empty(),
			qs(data.vvia_bot_name().value_or_empty()),
			data.vmedia(),
			data.vgrouped_id().value_or_empty(),
			data.vreply_to_random_id().value_or_empty());
	}, [&](const SecretApi::MTPDdecryptedMessage46 &data) {
		applied = applyInboundMessage(
			message,
			data.vrandom_id().v,
			data.vttl().v,
			qs(data.vmessage()),
			data.ventities().value_or_empty(),
			qs(data.vvia_bot_name().value_or_empty()),
			data.vmedia(),
			0,
			data.vreply_to_random_id().value_or_empty());
	}, [&](const SecretApi::MTPDdecryptedMessage23 &data) {
		applied = applyInboundMessage(
			message,
			data.vrandom_id().v,
			data.vttl().v,
			qs(data.vmessage()),
			{},
			QString(),
			&data.vmedia(),
			0,
			0);
	}, [&](const SecretApi::MTPDdecryptedMessage8 &data) {
		applied = applyInboundMessage(
			message,
			data.vrandom_id().v,
			0,
			qs(data.vmessage()),
			{},
			QString(),
			&data.vmedia(),
			0,
			0);
	}, [&](const SecretApi::MTPDdecryptedMessageService &data) {
		applied = commitInboundAction(
			message,
			data.vrandom_id().v,
			data.vaction());
	}, [&](const SecretApi::MTPDdecryptedMessageService8 &data) {
		applied = commitInboundAction(
			message,
			data.vrandom_id().v,
			data.vaction());
	});
	return applied;
}

bool Chat::applyInboundMessage(
		const PendingInbound &message,
		uint64 randomId,
		int32 ttl,
		const QString &text,
		const QVector<SecretApi::MTPMessageEntity> &entities,
		const QString &viaBotName,
		const SecretApi::MTPDecryptedMessageMedia *media,
		uint64 groupedId,
		uint64 replyToRandomId) {
	const auto textOnly = !media
		|| media->type() == SecretApi::mtpc_decryptedMessageMediaEmpty
		|| media->type()
			== SecretApi::mtpc_decryptedMessageMediaWebPage;
	if (text.size() > kMaxInboundTextLength || (textOnly && text.isEmpty())) {
		return commitInbound(message, nullptr);
	}
	const auto duplicate = hasSeenRandomId(randomId);
	if (!duplicate) {
		return false;
	} else if (*duplicate) {
		return commitInbound(message, nullptr);
	}
	auto record = HistoryRecord{
		.msgId = _state.lastMsgId + 1,
		.randomId = randomId,
		.unread = true,
		.ttl = std::clamp(ttl, 0, kMaxTtl),
		.date = message.date,
		.text = text,
		.entitiesTl = SerializeEntities(entities),
		.mediaTl = textOnly ? QByteArray() : SerializeMedia(*media),
		.file = textOnly ? EnvelopeFile() : message.file,
		.groupedId = textOnly ? 0 : groupedId,
		.replyToRandomId = replyToRandomId,
		.viaBotName = viaBotName,
	};
	return commitInbound(message, &record);
}

bool Chat::commitInboundAction(
		const PendingInbound &message,
		uint64 randomId,
		const SecretApi::MTPDecryptedMessageAction &action) {
	const auto duplicate = hasSeenRandomId(randomId);
	if (!duplicate) {
		return false;
	} else if (*duplicate) {
		return commitInbound(message, nullptr);
	}
	const auto ttlChange = action.type()
		== SecretApi::mtpc_decryptedMessageActionSetMessageTTL;
	const auto screenshot = action.type()
		== SecretApi::mtpc_decryptedMessageActionScreenshotMessages;
	if (ttlChange || screenshot) {
		auto ttl = 0;
		if (ttlChange) {
			const auto &data = action
				.c_decryptedMessageActionSetMessageTTL();
			ttl = data.vttl_seconds().v;
		}
		if (ttl < 0) {
			return commitInbound(message, nullptr);
		}
		auto record = HistoryRecord{
			.msgId = _state.lastMsgId + 1,
			.randomId = randomId,
			.ttlChange = ttlChange,
			.screenshot = screenshot,
			.ttl = std::min(ttl, kMaxTtl),
			.date = message.date,
		};
		return commitInbound(message, &record);
	}
	if (action.type()
		== SecretApi::mtpc_decryptedMessageActionReadMessages) {
		return commitContentRead(
			message,
			randomId,
			action.c_decryptedMessageActionReadMessages()
				.vrandom_ids().v);
	}
	switch (action.type()) {
	case SecretApi::mtpc_decryptedMessageActionRequestKey:
	case SecretApi::mtpc_decryptedMessageActionAcceptKey:
	case SecretApi::mtpc_decryptedMessageActionCommitKey:
	case SecretApi::mtpc_decryptedMessageActionAbortKey: {
		const auto applyAction = [&] {
			action.match(
				[&](const RequestKeyAction &data) {
					applyRekeyRequest(
						data.vexchange_id().v,
						qba(data.vg_a()));
				},
				[&](const AcceptKeyAction &data) {
					const auto key
						= data.vkey_fingerprint().v;
					applyRekeyAccept(
						data.vexchange_id().v,
						qba(data.vg_b()),
						uint64(key));
				},
				[&](const CommitKeyAction &data) {
					const auto key
						= data.vkey_fingerprint().v;
					applyRekeyCommit(
						data.vexchange_id().v,
						uint64(key));
				},
				[&](const AbortKeyAction &data) {
					const auto id = data.vexchange_id().v;
					applyRekeyAbort(id);
				},
				[&](const auto &) {
					Unexpected("Rekey action type.");
				});
			return commitInbound(message, nullptr);
		};
		if (!commitProtocolState(applyAction)) {
			return false;
		}
		rememberRandomId(randomId);
		return true;
	}
	}
	if (action.type()
		== SecretApi::mtpc_decryptedMessageActionFlushHistory) {
		if (!clearHistory([&](Fn<bool()> clear) {
			return commitInbound(message, nullptr, std::move(clear));
		})) {
			return false;
		}
		rememberRandomId(randomId);
		return true;
	}
	return applyInboundAction(message, randomId, action)
		&& commitInbound(
		message,
		nullptr);
}

bool Chat::commitInbound(
		const PendingInbound &message,
		HistoryRecord *record,
		Fn<bool()> storeChanges) {
	auto state = _state;
	const auto wipe = gsl::finally([&] { WipeState(state); });
	if (record) {
		state.lastMsgId = record->msgId;
		if (record->ttlChange) {
			state.ttl = record->ttl;
		}
	}
	if (message.seq >= 0) {
		++state.inSeqNo;
		state.hisInSeqNo = message.ack;
		if (message.version == 2 && state.mtprotoV2Watermark < 0) {
			state.mtprotoV2Watermark = message.seq;
		}
	}
	auto acknowledged = std::vector<uint64>();
	if (message.seq >= 0) {
		std::erase_if(
			state.outbox,
			[&](OutboxOp &op) {
			if (!op.sent || op.seq >= message.ack) {
				return false;
			}
			acknowledged.push_back(op.randomId);
			WipeAndClear(op.wrapper);
			return true;
		});
	}
	if (message.keyFingerprint
		&& message.keyFingerprint == state.keyFingerprint) {
		++state.keyInCount;
		if (state.pendingInbound.empty()) {
			WipeAndClear(state.oldKey);
			state.oldKeyFingerprint = 0;
		}
	}
	const auto committed = session().local().secretChatTransaction([&] {
		if (storeChanges && !storeChanges()) {
			return false;
		}
		for (const auto randomId : acknowledged) {
			if (!outboxLogRemove(randomId)) {
				return false;
			}
		}
		return (!record || logAppend(*record))
			&& _owner->saveState(state);
	});
	if (!committed) {
		if (record) {
			WipeRecord(*record);
		}
		return false;
	}
	std::swap(_state, state);
	for (const auto randomId : acknowledged) {
		_sendRetries.remove(randomId);
		afterProtocolCommit([=] { cancelSendRequests(randomId); });
	}
	if (record) {
		rememberRandomId(record->randomId);
		if (!record->ttlChange && !record->screenshot) {
			rememberItem(record->randomId, record->msgId);
		}
		_history.push_back(std::move(*record));
		if (_history.back().ttlChange || _history.back().screenshot) {
			showServiceRecord(_history.back());
		} else if (_history.back().mediaTl.isEmpty()) {
			showTextMessage(_history.back());
		} else if (arrivalWindowed()) {
			materializeArrived(int(_history.size()) - 1);
		} else {
			materializeNewRecord(_history.back());
		}
	}
	return true;
}

void Chat::showTextMessage(const HistoryRecord &record) {
	if (arrivalWindowed()) {
		materializeArrived(int(_history.size()) - 1);
		return;
	}
	const auto replyTo = recordReplyTo(record);
	history()->addNewLocalMessage(
		{
			.id = MsgId(record.msgId),
			.flags = MessageFlag::HasFromId
				| (replyTo
					? MessageFlag::HasReplyInfo
					: MessageFlag())
				| (record.out
					? NewMessageFlags(_peer)
					: MessageFlags(
					MessageFlag::ClientSideUnread)),
			.from = record.out
				? session().userPeerId()
				: user()->id,
			.replyTo = replyTo,
			.date = record.date,
			.viaBotName = record.viaBotName,
		},
		TextWithEntities{
			record.text,
			RecordEntities(&session(), record, record.text),
		},
		MTP_messageMediaEmpty());
}

uint64 Chat::replyRandomIdFor(MsgId replyTo) const {
	if (!replyTo) {
		return 0;
	}
	if (const auto cached = cachedHead(replyTo.bare)) {
		return cached->randomId;
	}
	const auto record = readHead(replyTo.bare);
	return record ? record->randomId : 0;
}

FullReplyTo Chat::recordReplyTo(const HistoryRecord &record) const {
	if (!record.replyToRandomId) {
		return {};
	}
	const auto reply = itemByRandomId(record.replyToRandomId);
	return reply
		? FullReplyTo{ .messageId = reply->fullId() }
		: FullReplyTo();
}

HistoryItem *Chat::createMaterializedItem(const HistoryRecord &record) {
	if (ExpiredAt(record.destroyAt, base::unixtime::now())) {
		return nullptr;
	}
	if (!record.payloadLoaded) {
		ensurePayloadAt(recordIndexByMsgId(MsgId(record.msgId)));
	}
	if (ExpiredAt(record.destroyAt, base::unixtime::now())) {
		return nullptr;
	}
	if (record.ttlChange) {
		return createTtlChangeMessage(
			record.msgId,
			record.out,
			record.ttl,
			record.date);
	} else if (record.screenshot) {
		return createScreenshotMessage(record.msgId, record.date);
	}
	const auto replyTo = recordReplyTo(record);
	const auto item = record.mediaTl.isEmpty()
		? history()->makeMessage(
			{
				.id = MsgId(record.msgId),
				.flags = MessageFlag::Local
					| OutboxSendStatus(_state, record)
					| MessageFlag::HasFromId
					| (replyTo
						? MessageFlag::HasReplyInfo
						: MessageFlag())
					| (record.out
					? MessageFlags(MessageFlag::Outgoing)
						: MessageFlags(record.unread
							? MessageFlag::
							ClientSideUnread
							: MessageFlag())),
				.from = record.out
					? session().userPeerId()
					: user()->id,
				.replyTo = replyTo,
				.date = record.date,
				.viaBotName = record.viaBotName,
			},
			TextWithEntities{
				record.text,
				RecordEntities(
					&session(),
					record,
					record.text),
			},
			MTP_messageMediaEmpty()).get()
		: createMaterializedMediaItem(record);
	if (record.destroyAt > 0 && item) {
		item->applyTTL(record.destroyAt);
		if (ExpiredAt(record.destroyAt, base::unixtime::now())) {
			item->destroy();
			return nullptr;
		}
	}
	return item;
}

void Chat::materializeRecord(const HistoryRecord &record) {
	if (const auto item = createMaterializedItem(record)) {
		history()->addCreatedLocalMessage(
			not_null<HistoryItem*>(
			item));
	}
}

void Chat::materializeNewRecord(const HistoryRecord &record) {
	if (const auto item = createMaterializedItem(record)) {
		history()->addNewLocalMessage(not_null<HistoryItem*>(item));
	}
}

void Chat::addLocalFileItem(
		HistoryRecord &record,
		const TextWithEntities &caption,
		const MaterializedMedia &preview) {
	const auto shownCaption = TextWithEntities{
		caption.text,
		RecordEntities(&session(), record, caption.text),
	};
	const auto replyTo = recordReplyTo(record);
	auto fields = HistoryItemCommonFields{
		.id = MsgId(record.msgId),
		.flags = NewMessageFlags(_peer)
			| MessageFlag::HasFromId
			| (replyTo
				? MessageFlag::HasReplyInfo
				: MessageFlag()),
		.from = session().userPeerId(),
		.replyTo = replyTo,
		.date = record.date,
		.groupedId = record.groupedId,
		.mediaSpoiler = isCovered(record),
	};
	if (preview.document) {
		history()->addNewLocalMessage(
			std::move(fields),
			preview.document,
			shownCaption);
	} else {
		history()->addNewLocalMessage(
			std::move(fields),
			not_null<PhotoData*>(preview.photo),
			shownCaption);
	}
}

void Chat::refreshWindowReplies() {
	for (const auto &record : _history) {
		if (!record.replyToRandomId) {
			continue;
		}
		const auto item = session().data().message(
			_peer->id,
			MsgId(record.msgId));
		if (!item) {
			continue;
		}
		if (const auto reply = item->Get<HistoryMessageReply>()) {
			if (!reply->resolvedMessage
				&& reply->messageId()
				&& session().data().message(_peer->id, reply->messageId())) {
				reply->updateData(item, true);
			}
		} else if (const auto replyTo = recordReplyTo(record)) {
			item->applyReplyTo(replyTo.messageId.msg);
		}
	}
}

void Chat::scheduleTtlCheck() {
	const auto now = base::unixtime::now();
	auto &local = session().local();
	auto nearest = local.nextSecretChatDeadline(id(), 0);
	if (nearest && ExpiredAt(*nearest, now)) {
		const auto expiredIds = local.expiredSecretChatMessageIds(
			id(),
			now,
			1,
			TimeId(0),
			int64(0));
		if (expiredIds && expiredIds->empty()) {
			nearest = local.nextSecretChatDeadline(id(), now);
		}
	}
	if (!nearest) {
		nearest = TimeId(0);
		for (const auto &record : _history) {
			if (record.destroyAt > 0
				&& (!*nearest
					|| record.destroyAt < *nearest)) {
				nearest = record.destroyAt;
			}
		}
	}
	if (!*nearest) {
		_ttlRefusalRetryAt = 0;
		_ttlRefusalDelaySeconds = 0;
		_ttlTimer.cancel();
		return;
	}
	auto delay = TtlCheckDelay(*nearest, now);
	if (_ttlRefusalRetryAt > now
		&& ExpiredAt(*nearest, now)) {
		delay = std::max(delay, crl::time((_ttlRefusalRetryAt - now) * 1000));
	} else if (_ttlRefusalRetryAt) {
		_ttlRefusalRetryAt = 0;
	}
	_ttlTimer.callOnce(delay);
}

void Chat::applyHistoryCounts() {
	const auto history = this->history();
	if (_state.inboxReadTillId == INT64_MAX) {
		history->setUnreadCount(0);
	} else {
		const auto unread = session().local().countSecretChatHeads(
			id(),
			{
				.filter = HeadFilter::Inbox,
				.first = _state.inboxReadTillId + 1,
			});
		if (unread) {
			history->setUnreadCount(*unread);
		}
	}
	if (_state.outboxReadTillId > 0) {
		history->outboxRead(MsgId(_state.outboxReadTillId));
	}
}

bool Chat::logAppend(HistoryRecord &record) {
	return writeRecord(record, false);
}

void Chat::logUpdate(const HistoryRecord &record) {
	(void)writeHead(record);
}

bool Chat::outboxLogAppend(const OutboxOp &op) {
	return _owner->logOutbox(
		id(),
		{
			.type = Storage::details::SecretChatLogOp::Type::
				Append,
			.key = qint64(op.randomId),
			.payload = SerializeOutboxOp(op),
		});
}

bool Chat::outboxLogUpdate(const OutboxOp &op) {
	return _owner->logOutbox(
		id(),
		{
			.type = Storage::details::SecretChatLogOp::Type::
				Update,
			.key = qint64(op.randomId),
			.payload = SerializeOutboxOp(op),
		});
}

bool Chat::outboxLogRemove(uint64 randomId) {
	return _owner->logOutbox(
		id(),
		{
			.type = Storage::details::SecretChatLogOp::Type::
				Remove,
			.key = qint64(randomId),
		});
}

bool Chat::outboxLogClear() {
	return _owner->logOutbox(
		id(),
		{
			.type = Storage::details::SecretChatLogOp::Type::
				Clear,
		});
}

void Chat::rememberItem(uint64 randomId, int64 msgId) {
	_randomIdToMsgId[randomId] = msgId;
}

void Chat::startDestroyCountdown(HistoryRecord &record, TimeId destroyAt) {
	record.destroyAt = destroyAt;
	if (record.file.valid()) {
		const auto localId = Instance::localFileId(
			id(), { record.msgId, record.randomId });
		_owner->setFileExpiration(localId, destroyAt);
	}
	if (const auto item = session().data().message(
			_peer->id,
			MsgId(record.msgId))) {
		if (const auto media = item->media()) {
			if (const auto photo = media->photo()) {
				photo->setSecretExpiration(destroyAt);
			} else if (const auto document = media->document()) {
				document->setSecretExpiration(destroyAt);
			}
		}
		item->applyTTL(destroyAt);
	}
}

HistoryItem *Chat::itemByRandomId(uint64 randomId) const {
	const auto found = _randomIdToMsgId.find(randomId);
	return (found != end(_randomIdToMsgId))
		? session().data().message(_peer->id, MsgId(found->second))
		: nullptr;
}

std::optional<bool> Chat::hasSeenRandomId(uint64 randomId) const {
	if (_seenRandomIds.contains(randomId)
		|| _olderSeenRandomIds.contains(randomId)) {
		return true;
	}
	const auto count = session().local().countSecretChatHeads(
		id(),
		{ .filter = HeadFilter::RandomId, .randomId = randomId });
	return count ? std::make_optional(*count > 0) : std::nullopt;
}

bool Chat::rememberRandomId(uint64 randomId) {
	if (_seenRandomIds.contains(randomId)
		|| _olderSeenRandomIds.contains(randomId)) {
		return false;
	}
	if (_seenRandomIds.size() >= kSeenRandomIdsLimit) {
		_olderSeenRandomIds = std::move(_seenRandomIds);
		_seenRandomIds.clear();
	}
	_seenRandomIds.emplace(randomId);
	return true;
}

bool Chat::applyInboundAction(
		const PendingInbound &message,
		uint64 randomId,
		const SecretApi::MTPDecryptedMessageAction &action) {
	if (action.type()
		== SecretApi::mtpc_decryptedMessageActionDeleteMessages) {
		if (!randomId) {
			LOG(("SecretChats Info: malformed delete random_id in chat %1."
				).arg(_state.rawId));
			return true;
		}
		const auto duplicate = hasSeenRandomId(randomId);
		if (!duplicate) {
			return false;
		} else if (*duplicate) {
			return true;
		}
		const auto result = applyDeleteMessages(
			action.c_decryptedMessageActionDeleteMessages()
				.vrandom_ids().v,
			Storage::details::InboundDeletionWitness{randomId,
				std::max(message.seq, 0)});
		if (!result.accepted()) {
			return false;
		}
		rememberRandomId(randomId);
		return true;
	}
	if (!rememberRandomId(randomId)) {
		LOG(("SecretChats Info: duplicate random_id in chat %1."
			).arg(_state.rawId));
		return true;
	}
	if (action.type() == SecretApi::mtpc_decryptedMessageActionResend) {
		const auto &data = action.c_decryptedMessageActionResend();
		if (!serveResend(data.vstart_seq_no().v, data.vend_seq_no().v)) {
			_seenRandomIds.remove(randomId);
			return false;
		}
		return true;
	}
	action.match([&](
			const NotifyLayerAction
				&data) {
		if (data.vlayer().v > _state.hisLayer) {
			_state.hisLayer = data.vlayer().v;
			syncPeer();
		}
	},
		[&](const SecretApi::MTPDdecryptedMessageActionNoop &) {
	},
		[&](const auto &data) {
		LOG(("SecretChats Info: unhandled action %1 in chat %2."
			).arg(
				int(action.type())
			).arg(_state.rawId));
	});
	return true;
}

void Chat::readHistory() {
	const auto heads = queryHeads({
		.filter = HeadFilter::Inbound,
		.limit = 1,
		.newestFirst = true,
	});
	if (heads && !heads->empty()) {
		const auto &record = heads->front();
		readUpToDate(record.date, MsgId(record.msgId));
	}
}

void Chat::readHistoryTill(not_null<HistoryItem*> till) {
	readUpToDate(till->date(), till->id);
}

bool Chat::isCovered(const HistoryRecord &record) const {
	if (record.ttl <= 0 || record.mediaTl.isEmpty()) {
		return false;
	}
	return CoveredMedia(record.mediaTl, record.ttl);
}

bool Chat::countdownOnOpen(const HistoryRecord &record) const {
	if (record.ttl <= 0 || record.mediaTl.isEmpty()) {
		return false;
	}
	return CountdownOnOpen(record.mediaTl, record.ttl);
}

bool Chat::peerReportsOpen(const HistoryRecord &record) const {
	return (record.ttl <= kPeerReportsOpenMaxTtl)
		&& countdownOnOpen(
		record);
}

void Chat::scrubRecordMedia(const HistoryRecord &record) {
	auto &data = session().data();
	const auto cache = data.secretChatCache(id());
	const auto item = data.message(_peer->id, MsgId(record.msgId));
	const auto view = item ? item->media() : nullptr;
	const auto document = view ? view->document() : nullptr;
	const auto photo = view ? view->photo() : nullptr;
	const auto liveDocument = (document && document->secretChatId() == id())
		? document : nullptr;
	const auto livePhoto = (photo && photo->secretChatId() == id())
		? photo : nullptr;
	const auto localId = Instance::localFileId(
		id(), { record.msgId, record.randomId });
	const auto envelopeDocument = record.file.valid()
		? data.secretDocument(localId).get()
		: nullptr;
	const auto envelopePhoto = record.file.valid()
		? data.secretPhoto(localId).get()
		: nullptr;

	if (cache && record.file.valid()) {
		cache->remove(StorageFileLocation::Encrypted(
			record.file.dcId, record.file.id, record.file.accessHash, localId
		).cacheKey());
		const auto location = StorageFileLocation(
			record.file.dcId,
			session().userId(),
			MTP_inputEncryptedFileLocation(
				MTP_long(record.file.id),
				MTP_long(record.file.accessHash)));
		cache->remove(
			Data::DocumentCacheKey(
				record.file.dcId,
				record.file.id));
		cache->remove(
			Data::DocumentThumbCacheKey(
				record.file.dcId,
				record.file.id));
		if (const auto key = location.cacheKey()) {
			cache->remove(key);
		}
	}
	if (liveDocument) {
		liveDocument->cancel();
		if (const auto active = liveDocument->activeMediaView()) {
			active->wipeBytes();
		}
		if (cache) {
			cache->remove(liveDocument->secretFileCacheKey());
			cache->remove(liveDocument->cacheKey());
			cache->remove(liveDocument->goodThumbnailCacheKey());
		}
	}
	if (envelopeDocument && envelopeDocument != liveDocument) {
		envelopeDocument->cancel();
		if (const auto active = envelopeDocument->activeMediaView()) {
			active->wipeBytes();
		}
		if (cache) {
			cache->remove(envelopeDocument->secretFileCacheKey());
			cache->remove(envelopeDocument->cacheKey());
			cache->remove(
				envelopeDocument->goodThumbnailCacheKey());
		}
	}
	if (livePhoto) {
		livePhoto->cancel();
		if (const auto active = livePhoto->activeMediaView()) {
			active->wipeBytes();
		}
		livePhoto->clearLocalCache();
	}
	if (envelopePhoto && envelopePhoto != livePhoto) {
		envelopePhoto->cancel();
		if (const auto active = envelopePhoto->activeMediaView()) {
			active->wipeBytes();
		}
		envelopePhoto->clearLocalCache();
	}
	for (const auto document : { liveDocument, envelopeDocument }) {
		if (document) {
			document->setSecretExpiration(1);
		}
	}
	for (const auto photo : { livePhoto, envelopePhoto }) {
		if (photo) {
			photo->setSecretExpiration(1);
		}
	}
	if (record.file.valid()) {
		_owner->releaseFileSecret(localId);
	}
}

bool Chat::mediaCovered(MsgId msgId) const {
	const auto index = const_cast<Chat*>(this)->ensureHead(msgId.bare);
	if (index < 0) {
		return false;
	}
	const auto &record = _history[index];
	if (ExpiredAt(record.destroyAt, base::unixtime::now())) {
		return true;
	}
	const_cast<Chat*>(this)->ensurePayloadAt(index);
	return isCovered(record);
}

int32 Chat::mediaTtl(MsgId msgId) const {
	if (const auto cached = cachedHead(msgId.bare)) {
		return cached->ttl;
	}
	const auto head = readHead(msgId.bare);
	return head ? head->ttl : 0;
}

bool Chat::openTimedMedia(MsgId msgId) {
	const auto index = ensureHead(msgId.bare);
	if (index < 0 || !recordAccessible(msgId)) {
		return false;
	}
	const auto i = &_history[index];
	if (i->out || i->ttl <= 0 || i->destroyAt) {
		return true;
	}
	ensurePayloadAt(index);
	if (!i->payloadLoaded || i->payloadUnreadable) {
		return false;
	} else if (i->mediaTl.isEmpty()) {
		return true;
	}
	const auto deadline = base::unixtime::now() + i->ttl;
	const auto write = [&] {
		auto head = *i;
		head.destroyAt = deadline;
		return writeHead(head);
	};
	const auto saved = (_state.state == State::Ready)
		? sendServiceAction(
			SecretApi::MTP_decryptedMessageActionReadMessages(
			MTP_vector<MTPlong>(
				QVector<MTPlong>{ MTP_long(
				i->randomId) })),
				nullptr,
			write)
		: session().local().secretChatTransaction(write);
	if (!saved) {
		return false;
	}
	startDestroyCountdown(*i, deadline);
	scheduleTtlCheck();
	return !ExpiredAt(deadline, base::unixtime::now());
}

bool Chat::writeDeadlines(const base::flat_map<int64, TimeId> &deadlines) {
	for (const auto &[id, deadline] : deadlines) {
		const auto index = recordIndexByMsgId(MsgId(id));
		if (index >= int(
			_history.size())
			|| _history[index].msgId != id) {
			return false;
		}
		auto head = _history[index];
		head.destroyAt = deadline;
		if (!writeHead(head)) {
			return false;
		}
	}
	return true;
}

void Chat::publishDeadlines(const base::flat_map<int64, TimeId> &deadlines) {
	for (const auto &[id, deadline] : deadlines) {
		const auto index = recordIndexByMsgId(MsgId(id));
		if (index < int(
			_history.size())
			&& _history[index].msgId == id) {
			startDestroyCountdown(_history[index], deadline);
		}
	}
	if (!deadlines.empty()) {
		scheduleTtlCheck();
	}
}

bool Chat::commitContentRead(
		const PendingInbound &message,
		uint64 randomId,
		const QVector<MTPlong> &randomIds) {
	const auto now = base::unixtime::now();
	auto deadlines = base::flat_map<int64, TimeId>();
	for (const auto &target : randomIds) {
		const auto eligible = [&](const HistoryRecord &record) {
			return record.randomId == uint64(target.v)
				&& record.out
				&& !record.ttlChange
				&& !record.screenshot;
		};
		constexpr auto kPageLimit = 1024;
		auto last = std::numeric_limits<int64>::max();
		while (true) {
			const auto records = queryHeads({
				.filter = HeadFilter::RandomId,
				.last = last,
				.randomId = uint64(target.v),
				.limit = kPageLimit,
				.newestFirst = true,
			});
			if (!records) {
				return false;
			} else if (records->empty()) {
				break;
			}
			const auto found = ranges::find_if(*records, eligible);
			if (found != end(*records)) {
				if (found->ttl > 0 && !found->destroyAt) {
					deadlines.emplace(found->msgId, now + found->ttl);
					(void)cacheHead(*found);
				}
				break;
			}
			last = records->back().msgId - 1;
		}
	}
	if (!commitInbound(
		message,
		nullptr,
		[&] { return writeDeadlines(deadlines); })) {
		return false;
	}
	rememberRandomId(randomId);
	publishDeadlines(deadlines);
	return true;
}

void Chat::readUpToDate(TimeId maxDate, MsgId tillId) {
	auto till = tillId ? tillId.bare : int64(0);
	if (!till) {
		const auto heads = queryHeads({
			.filter = HeadFilter::Inbox,
			.maxDate = maxDate,
			.limit = 1,
			.newestFirst = true,
		});
		if (!heads) {
			return;
		}
		if (!heads->empty()) {
			till = heads->front().msgId;
		}
	}
	const auto newTill = std::max(_state.inboxReadTillId, till);
	if (newTill > _state.inboxReadTillId) {
		const auto now = base::unixtime::now();
		auto deadlines = base::flat_map<int64, TimeId>();
		auto complete = true;
		constexpr auto kPageLimit = 1024;
		auto first = int64(1);
		while (true) {
			auto heads = queryHeads({
				.filter = HeadFilter::InboxTtl,
				.first = first,
				.last = newTill,
				.limit = kPageLimit,
			});
			if (!heads) {
				return;
			} else if (heads->empty()) {
				break;
			}
			const auto pageLast = heads->back().msgId;
			auto indexes = std::vector<int>();
			indexes.reserve(heads->size());
			for (auto &record : *heads) {
				indexes.push_back(cacheHead(std::move(record)));
			}
			auto wasLoaded = std::vector<char>(indexes.size(), 0);
			for (auto j = 0; j != int(indexes.size()); ++j) {
				wasLoaded[j]
					= _history[indexes[j]].payloadLoaded ? 1 : 0;
			}
			ensurePayloadsAt(indexes);
			for (auto j = 0; j != int(indexes.size()); ++j) {
				auto &record = _history[indexes[j]];
				if (record.payloadUnreadable) {
					deadlines.emplace(record.msgId, now + record.ttl);
					continue;
				} else if (!record.payloadLoaded) {
					complete = false;
					break;
				} else if (countdownOnOpen(record)) {
					continue;
				}
				deadlines.emplace(record.msgId, now + record.ttl);
			}
			for (auto j = 0; j != int(indexes.size()); ++j) {
				const auto index = indexes[j];
				if (!wasLoaded[j]
					&& !(index >= _windowLo
						&& index <= _windowHi)) {
					unloadPayloadAt(index);
				}
			}
			if (!complete) {
				break;
			}
			first = pageLast + 1;
		}
		auto state = _state;
		const auto wipe = gsl::finally([&] { WipeState(state); });
		state.inboxReadTillId = newTill;
		state.inboxReadKnown = true;
		if (!complete
			|| !session().local().secretChatTransaction(
				[&] {
			return writeDeadlines(
				deadlines)
				&& _owner->saveState(
				state);
		})) {
			return;
		}
		std::swap(_state, state);
		updateUnreadFlags();
		publishDeadlines(deadlines);
	}
	if (const auto history = session().data().historyLoaded(_peer)) {
		for (const auto &block : history->blocks) {
			for (const auto &view : block->messages) {
				const auto item = view->data();
				if (!item->out()
					&& item->date() <= maxDate
					&& item->unread(history)) {
					item->markClientSideAsRead();
				}
			}
		}
		applyHistoryCounts();
		if (tillId) {
			history->setInboxReadTill(tillId);
		}
		history->updateChatListEntry();
	}
	if (maxDate > _readTillDate) {
		_readTillDate = maxDate;
		_api.request(
			MTPmessages_ReadEncryptedHistory(
				inputChat(),
				MTP_int(maxDate)
			)).send();
	}
}

void Chat::applyMessagesRead(TimeId maxDate, TimeId readAt) {
	const auto latest = queryHeads({
		.filter = HeadFilter::Outbound,
		.maxDate = maxDate,
		.limit = 1,
		.newestFirst = true,
	});
	const auto readTillId = (latest && !latest->empty())
		? latest->front().msgId : int64(0);
	auto deadlines = base::flat_map<int64, TimeId>();
	auto complete = latest.has_value();
	constexpr auto kPageLimit = 1024;
	constexpr auto kChunk = 256;
	auto first = int64(1);
	while (complete) {
		auto candidates = queryHeads({
			.filter = HeadFilter::OutboxTtl,
			.first = first,
			.maxDate = maxDate,
			.limit = kPageLimit,
		});
		if (!candidates) {
			complete = false;
			break;
		} else if (candidates->empty()) {
			break;
		}
		const auto pageLast = candidates->back().msgId;
		const auto count = int(candidates->size());
		for (auto lo = 0; lo < count && complete; lo += kChunk) {
			const auto hi = std::min(lo + kChunk, count);
			auto indexes = std::vector<int>();
			indexes.reserve(hi - lo);
			for (auto index = lo; index != hi; ++index) {
				indexes.push_back(cacheHead(std::move((*candidates)[index])));
			}
			auto wasLoaded = std::vector<char>(indexes.size(), 0);
			for (auto j = 0; j != int(indexes.size()); ++j) {
				wasLoaded[j]
					= _history[indexes[j]].payloadLoaded ? 1 : 0;
			}
			ensurePayloadsAt(indexes);
			for (const auto index : indexes) {
				const auto &record = _history[index];
				if (record.payloadUnreadable) {
					deadlines.emplace(record.msgId, readAt + record.ttl);
					continue;
				} else if (!record.payloadLoaded) {
					complete = false;
					break;
				} else if (peerReportsOpen(record)) {
					continue;
				}
				deadlines.emplace(record.msgId, readAt + record.ttl);
			}
			for (auto j = 0; j != int(indexes.size()); ++j) {
				const auto index = indexes[j];
				if (!wasLoaded[j]
					&& !(index >= _windowLo
						&& index <= _windowHi)) {
					unloadPayloadAt(index);
				}
			}
		}
		if (!complete) {
			break;
		}
		first = pageLast + 1;
	}
	const auto advanced = (readTillId > _state.outboxReadTillId);
	if (complete && !advanced && deadlines.empty()) {
		return;
	}
	auto state = _state;
	const auto wipe = gsl::finally([&] { WipeState(state); });
	state.outboxReadTillId = std::max(state.outboxReadTillId, readTillId);
	if (!complete
		|| !session().local().secretChatTransaction([&] {
		return writeDeadlines(deadlines) && _owner->saveState(state);
	})) {
		const auto schedule = _pendingReadReceipts.empty();
		const auto i = _pendingReadReceipts.find(maxDate);
		if (i == end(_pendingReadReceipts)) {
			_pendingReadReceipts.emplace(maxDate, readAt);
		} else {
			i->second = std::min(i->second, readAt);
		}
		if (schedule) {
			base::call_delayed(
				1000,
				[weak = base::make_weak(this)] {
				if (weak) {
					const auto receipts = base::take(
						weak->_pendingReadReceipts);
					for (const auto &[date, observed] :
						receipts) {
						weak->applyMessagesRead(
							date,
							observed);
					}
				}
			});
		}
		return;
	}
	std::swap(_state, state);
	publishDeadlines(deadlines);
	if (advanced) {
		if (const auto history = session().data().historyLoaded(
			_peer)) {
			history->outboxRead(MsgId(readTillId));
		}
	}
}

bool Chat::requestResend(int32 fromRaw, int32 tillRaw) {
	Expects(fromRaw <= tillRaw);

	LOG(("SecretChats Info: requesting resend %1..%2 in chat %3."
		).arg(
			fromRaw
		).arg(
			tillRaw
		).arg(_state.rawId));
	return sendServiceAction(
		SecretApi::MTP_decryptedMessageActionResend(
			MTP_int(2 * fromRaw + xIn()),
			MTP_int(2 * tillRaw + xIn())));
}

bool Chat::serveResend(int32 startWire, int32 endWire) {
	const auto parity = 1 - xIn();
	if ((startWire % 2) != parity
		|| (endWire % 2) != parity
		|| startWire > endWire
		|| startWire < 0) {
		return failAndDiscard(u"Bad resend request bounds."_q)
			== InboundAdmission::Accepted;
	}
	const auto fromRaw = startWire / 2;
	const auto tillRaw = endWire / 2;
	if (tillRaw - fromRaw >= 1000) {
		return failAndDiscard(u"Too large resend request."_q)
			== InboundAdmission::Accepted;
	}
	const auto now = crl::now();
	if (now - _resendWindowStart > kResendWindow) {
		_resendWindowStart = now;
		_resendServedInWindow = 0;
	}
	_resendServedInWindow += (tillRaw - fromRaw + 1);
	if (_resendServedInWindow > kResendServedPerWindow) {
		LOG(("SecretChats Error: throttling resend flood in chat %1."
			).arg(_state.rawId));
		return true;
	}
	LOG(("SecretChats Info: serving resend %1..%2 in chat %3."
		).arg(
			fromRaw
		).arg(
			tillRaw
		).arg(_state.rawId));
	return serveResendRange(fromRaw, tillRaw, 1);
}

bool Chat::maybeServeEarlyResend(const PendingInbound &message) {
	const auto primes = PrimesView(message.object);
	auto from = primes.data();
	auto parsed = SecretApi::MTPDecryptedMessage();
	if (!parsed.read(from, primes.data() + primes.size())
		|| parsed.type() != SecretApi::mtpc_decryptedMessageService) {
		return true;
	}
	const auto &data = parsed.c_decryptedMessageService();
	return (data.vaction().type()
			!= SecretApi::mtpc_decryptedMessageActionResend)
		|| applyInboundAction(message, data.vrandom_id().v, data.vaction());
}

bool Chat::applyDiscarded(bool deleteHistory, bool notifyServer) {
	if (_pendingDiscard) {
		_pendingDiscard->deleteHistory |= deleteHistory;
		_pendingDiscard->notifyServer |= notifyServer;
		return false;
	}
	auto retryable = false;
	if (closeChat(notifyServer, deleteHistory, &retryable)) {
		return true;
	} else if (retryable) {
		_pendingDiscard = PendingDiscard{ deleteHistory, notifyServer };
		_owner->scheduleChatStorageRetry(id());
	} else {
		LOG(("SecretChats Error: could not persist discard for chat %1."
			).arg(rawId()));
	}
	return false;
}

void Chat::sendDiscard() {
	using Flag = MTPmessages_DiscardEncryption::Flag;
	_api.request(
		MTPmessages_DiscardEncryption(
			MTP_flags(_state.discardWithHistory
				? Flag::f_delete_history
				: Flag(0)),
			MTP_int(_state.rawId)
		)).done([weak = base::make_weak(this)] {
		if (!weak) {
			return;
		}
		weak->_state.discardPending = false;
		weak->persist();
	}).fail([weak = base::make_weak(this)](const MTP::Error &error) {
		if (!weak) {
			return;
		}
		LOG(("SecretChats Error: discardEncryption for %1 failed: %2."
			).arg(
				weak->_state.rawId)
			.arg(error.type()));
		weak->_state.discardPending = false;
		weak->persist();
	}).send();
}

void Chat::checkStillExists() {
	_api.request(
		MTPmessages_SetEncryptedTyping(
			MTP_inputEncryptedChat(
				MTP_int(_state.rawId),
				MTP_long(_state.accessHash)),
			MTP_boolFalse()
		)).fail([weak = base::make_weak(this)](const MTP::Error &error) {
		if (!weak) {
			return;
		}
		LOG(("SecretChats Info: existence check for %1 failed: %2."
			).arg(
				weak->_state.rawId)
			.arg(error.type()));
		if (error.type() == u"CHAT_ID_INVALID"_q
			|| error.type() == u"ENCRYPTION_ID_INVALID"_q
			|| error.type() == u"ENCRYPTION_DECLINED"_q) {
			weak->_owner->applyClosedRpcError(weak.get());
		}
	}).send();
}

void Chat::clearHandshake() {
	WipeAndClear(_state.exponent);
	_state.gaOrB = {};
}

void Chat::wipeKeys() {
	WipeAndClear(_state.key);
	_state.keyFingerprint = 0;
	WipeAndClear(_state.keyHash);
	WipeAndClear(_state.dhPrime);
	WipeAndClear(_state.oldKey);
	_state.oldKeyFingerprint = 0;
	clearRekey();
}

bool Chat::persist() {
	return _owner->saveState(_state);
}

void Chat::syncPeer() {
	_peer->setOut(_state.out);
	_peer->setState([&] {
		switch (_state.state) {
		case State::Requesting:
		case State::Waiting:
		case State::Accepting: return SecretChatState::Pending;
		case State::Ready: return SecretChatState::Ready;
		case State::Closed: return SecretChatState::Closed;
		}
		Unexpected("State in Chat::syncPeer.");
	}());
	_peer->setKeyHash(_state.keyHash);
	_peer->setLayer(_state.hisLayer);
	if (_peer->messagesTTL() != _state.ttl) {
		_peer->setMessagesTTL(_state.ttl);
	}
	if (const auto history = session().data().historyLoaded(_peer)) {
		history->updateChatListEntry();
	}
}

void Chat::registerChatListEntry() {
	const auto history = session().data().history(_peer->id);
	setupLocalEntry(history);
	if (_state.date > 0 && !history->chatListTimeId()) {
		history->setChatListTimeId(_state.date);
	}
	if (session().data().chatsListLoaded()) {
		showInChatList();
	}
}

void Chat::setupLocalEntry(not_null<History*> history) {
	history->setupLocalOnlyEntry();
	if (_state.folderId == Data::Folder::kId) {
		history->setFolder(session().data().folder(_state.folderId));
	}
}

void Chat::showInChatList() {
	const auto history = session().data().history(_peer->id);
	history->updateChatListSortPosition();

	if (const auto folder = history->folder()) {
		folder->updateChatListSortPosition();
	}
	if (_state.pinned && !history->isPinnedDialog(FilterId())) {
		session().data().setChatPinned(history, FilterId(), true);
	}
	restoreFilterPins();
}

void Chat::sendTyping(bool typing) {
	if (_state.state != State::Ready) {
		return;
	}
	_api.request(
		MTPmessages_SetEncryptedTyping(
			inputChat(),
			MTP_bool(typing))).done([] {
	}).fail([] {
	}).handleAllErrors().send();
}

void Chat::applyTyping() {
	session().data().sendActionManager().registerFor(
		history(),
		MsgId(0),
		user(),
		MTP_sendMessageTypingAction(),
		session().updates().requestingDifference()
			? 0
			: base::unixtime::now());
}

} // namespace SecretChats
