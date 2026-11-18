/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "secret_chats/secret_chats_chat.h"

#include "api/api_common.h"
#include "apiwrap.h"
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
#include "secret_chats/secret_chats_tl_view.h"
#include "secret_scheme.h"
#include "storage/details/storage_secret_chat_log.h"
#include "storage/storage_account.h"
#include "ui/text/format_values.h"

#include <bit>

namespace SecretChats {

using NotifyLayerAction = SecretApi::MTPDdecryptedMessageActionNotifyLayer;

namespace {

using ChatHelpers::BuildWrapper;
using ChatHelpers::RecordEntities;


constexpr auto kWrapperRandomBytes = 15;
constexpr auto kSeenRandomIdsLimit = 8192;
constexpr auto kMaxParkedEnvelopes = 64;
constexpr auto kMaxUnknownKeyParked = 16;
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

[[nodiscard]] bool SearchInjectPoint(const char *point) {
	const auto value = qEnvironmentVariable("TDESKTOP_SEARCH_INJECT");
	return value == QLatin1String(point);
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
	auto randomBytes = QByteArray(kWrapperRandomBytes, Qt::Uninitialized);
	base::RandomFill(randomBytes.data(), randomBytes.size());
	const auto layer = std::clamp(
		state.hisLayer,
		73,
		int(SecretApi::details::kCurrentLayer));
	const auto inSeqNo = 2 * state.inSeqNo + xIn;
	const auto outSeqNo = 2 * state.outSeqNo + (1 - xIn);
	++state.outSeqNo;
	const auto wrapped = SecretApi::MTPDecryptedMessageLayer(
		SecretApi::MTP_decryptedMessageLayer(
			MTP_bytes(randomBytes),
			MTP_int(layer),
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
	_searchLoadTimer.setCallback([=] { processSearchLoadChunk(); });
	_searchBackfillTimer.setCallback([=] { backfillSearchSlotsChunk(); });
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
	const auto relocations = _owner->restoreDeletionLocations(id());
	loadHistoryRecords(relocations);
	materializeStartupItems();
	scheduleTtlCheck();
	restoreOutbox();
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
		&& i->destroyAt <= base::unixtime::now()) {
		_ttlTimer.callOnce(0);
	}
}

Chat::~Chat() {
	WipeState(_state);
	wipePendingUploads();
	for (auto &record : _history) {
		WipeRecord(record);
	}
	wipeSearchSlots();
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
	switch (_state.state) {
	case State::Requesting: sendRequest(); break;
	case State::Waiting: break;
	case State::Accepting: sendAccept(); break;
	case State::Ready:
		if (_state.rekeyState == RekeyState::Committing) {
			finishRekeyCommit();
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
		)).done([=](const MTPEncryptedChat &result) {
		apply(result);
	}).fail([=](const MTP::Error &error) {
		LOG(("SecretChats Error: requestEncryption for %1 failed: %2."
			).arg(
				_state.rawId
			).arg(error.type()));

		if (_state.state == State::Requesting
			|| _state.state == State::Waiting) {
			_state.state = State::Closed;
			clearHandshake();
			persist();
			syncPeer();
		}
	}).send();
}

void Chat::sendAccept() {
	Expects(_state.state == State::Accepting);
	Expects(_state.key.size() == kKeySize);

	_api.request(
		MTPmessages_AcceptEncryption(
			MTP_inputEncryptedChat(
				MTP_int(_state.rawId),
				MTP_long(_state.accessHash)),
			MTP_bytes(_state.gaOrB),
			MTP_long(_state.keyFingerprint)
		)).done([=](const MTPEncryptedChat &result) {
		apply(result);
	}).fail([=](const MTP::Error &error) {
		if (error.type() == u"ENCRYPTION_ALREADY_ACCEPTED"_q) {
			if (_state.state == State::Accepting) {
				becomeReady();
			}
		} else {
			LOG(("SecretChats Error: acceptEncryption "
				"for %1 failed: %2."
				).arg(
					_state.rawId
				).arg(error.type()));
			if (_state.state == State::Accepting) {
				_state.state = State::Closed;
				clearHandshake();
				persist();
				syncPeer();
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
		applyDiscarded(data);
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
	processParked();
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
	if (!addTextMessage(
			msgId,
			randomId,
			true,
			false,
			_state.ttl,
			base::unixtime::now(),
			text.text,
			entities,
			QString(),
			replyToRandomId)) {
		return;
	}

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
	enqueueAndSend({
		.seq = seq,
		.randomId = randomId,
		.msgId = msgId,
		.wrapper = std::move(wrapper),
	});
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
	rememberItem(randomId, msgId);
	_history.push_back({
		.msgId = msgId,
		.randomId = randomId,
		.out = true,
		.ttl = _state.ttl,
		.date = date,
		.mediaTl = SerializeMedia(media),
		.replyToRandomId = replyToRandomId,
	});
	auto &record = _history.back();
	if (!logAppend(record)) {
		dropSendingMedia(msgId);
		return;
	}
	addLocalFileItem(
		record,
		tr::marked(),
		MTP_messageMediaEmpty(),
		document);
	if (arrivalWindowed()) {
		registerArrivedIndex(int(_history.size()) - 1);
	}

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
	enqueueAndSend({
		.seq = seq,
		.randomId = randomId,
		.msgId = msgId,
		.wrapper = std::move(wrapper),
	});
}

bool Chat::sendServiceAction(
		const SecretApi::MTPDecryptedMessageAction &action) {
	Expects(_state.state == State::Ready);

	const auto randomId = allocateRandomId();
	const auto message = SecretApi::MTP_decryptedMessageService(
		MTP_long(randomId),
		action);
	const auto seq = _state.outSeqNo;
	auto wrapper = BuildWrapper(_state, xIn(), message);
	return enqueueAndSend({
		.seq = seq,
		.randomId = randomId,
		.service = true,
		.wrapper = std::move(wrapper),
	});
}

void Chat::setTTL(int32 ttl) {
	if (_state.state != State::Ready || _state.ttl == ttl || ttl < 0) {
		return;
	}
	ttl = std::min(ttl, kMaxTtl);
	if (_state.ttl == ttl) {
		return;
	}
	applyTTL(true, ttl, base::unixtime::now());
	sendServiceAction(
		SecretApi::MTP_decryptedMessageActionSetMessageTTL(
			MTP_int(ttl)));
}

void Chat::applyTTL(bool out, int32 ttl, TimeId date) {
	ttl = std::clamp(ttl, 0, kMaxTtl);
	_state.ttl = ttl;
	persist();
	syncPeer();
	addTtlChangeMessage(++_state.lastMsgId, out, ttl, date);
}

void Chat::addTtlChangeMessage(
		int64 msgId,
		bool out,
		int32 ttl,
		TimeId date) {
	_history.push_back({
		.msgId = msgId,
		.out = out,
		.ttlChange = true,
		.ttl = ttl,
		.date = date,
	});
	if (!logAppend(_history.back())) {
		dropSendingMedia(msgId);
		return;
	}
	if (arrivalWindowed()) {
		materializeArrived(int(_history.size()) - 1);
		return;
	}
	showTtlChangeMessage(msgId, out, ttl, date);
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

void Chat::addScreenshotMessage(int64 msgId, TimeId date) {
	_history.push_back({
		.msgId = msgId,
		.screenshot = true,
		.date = date,
	});
	if (!logAppend(_history.back())) {
		dropSendingMedia(msgId);
		return;
	}
	if (arrivalWindowed()) {
		materializeArrived(int(_history.size()) - 1);
		return;
	}
	showScreenshotMessage(msgId, date);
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
	if (!clearMaterializedHistory()) {
		return false;
	}
	if (revoke && _state.state == State::Ready) {
		sendServiceAction(
			SecretApi::MTP_decryptedMessageActionFlushHistory());
	}
	return true;
}

bool Chat::clearMaterializedHistory() {
	if (!logClear()) {
		LOG(("SecretChats Error: could not clear the history of chat "
			"%1."
			).arg(_state.rawId));
		return false;
	}
	_randomIdToMsgId.clear();
	for (auto &record : _history) {
		scrubRecordMedia(record);
		WipeRecord(record);
	}
	_history.clear();
	_owner->wipeChatMedia(id());
	_windowLo = _windowHi = -1;
	if (const auto history = session().data().historyLoaded(_peer)) {
		history->clear(History::ClearType::ClearHistory);
		setupLocalEntry(history);
		history->updateChatListEntry();
	}
	return true;
}

bool Chat::enqueueAndSend(OutboxOp &&op) {
	++_state.keyOutCount;
	_state.outbox.push_back(std::move(op));
	if (!outboxLogAppend(_state.outbox.back())) {
		LOG(("SecretChats Error: not sending in chat %1: the outbox "
			"log did "
			"not reach the disk.").arg(_state.rawId));
		dropUnsentOp();
		return false;
	}
	if (!persist()) {
		LOG(("SecretChats Error: not sending in chat %1: the state "
			"did not "
			"reach the disk.").arg(_state.rawId));
		outboxLogRemove(_state.outbox.back().randomId);
		dropUnsentOp();
		return false;
	}
	sendOp(_state.outbox.back());
	maybeRekey();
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
	Expects(_state.state == State::Ready);
	Expects(_state.key.size() == kKeySize);

	const auto randomId = op.randomId;
	const auto data = Encrypt(
		bytes::make_span(_state.key),
		_state.keyFingerprint,
		bytes::make_span(op.wrapper),
		_state.out);
	const auto done = [=](
		const MTPmessages_SentEncryptedMessage &result) {
		result.match([&](const auto &data) {
			applySent(randomId, data.vdate().v);
		});
	};
	const auto fail = [=](const MTP::Error &error) {
		failSent(randomId, error);
	};

	const auto history = this->history();
	if (op.file.kind != OutboxFileKind::None) {
		const auto fileDone = [=](
			const MTPmessages_SentEncryptedMessage
						      &result) {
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
		return;
	}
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

void Chat::resendUnsent() {
	for (const auto &op : _state.outbox) {
		if (!op.sent) {
			sendOp(op);
		}
	}
}

void Chat::applySent(uint64 randomId, TimeId date) {
	const auto op = opByRandomId(randomId);
	if (!op) {
		return;
	}
	op->sent = true;
	_sendRetries.remove(randomId);
	outboxLogUpdate(*op);
	persist();
	if (const auto item = outboxItem(*op)) {
		item->markSent();
	}
}

void Chat::failUploadedFile(int64 msgId) {
	forgetPendingUpload(msgId);
	dropSendingMedia(msgId);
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
		markClosed();
		return;
	}

	const auto retries = ++_sendRetries[randomId];
	if (error.type() == u"MSG_WAIT_FAILED"_q && retries <= 5) {
		sendOp(*op);
		return;
	}
	if (const auto item = outboxItem(*op); item && item->isSending()) {
		item->sendFailed();
	}
}

OutboxOp *Chat::opByRandomId(uint64 randomId) {
	const auto i = ranges::find(
		_state.outbox,
		randomId,
		&OutboxOp::randomId);
	return (i != end(_state.outbox)) ? &*i : nullptr;
}

HistoryItem *Chat::outboxItem(const OutboxOp &op) const {
	return op.msgId
		? session().data().message(_peer->id, MsgId(op.msgId))
		: nullptr;
}

void Chat::wipeOutbox() {
	for (auto &op : _state.outbox) {
		if (const auto item = outboxItem(
			op); item && item->isSending()) {
			item->sendFailed();
		}
		WipeAndClear(op.wrapper);
	}
	if (!_state.outbox.empty()) {
		outboxLogClear();
	}
	_state.outbox.clear();
	_sendRetries.clear();
	_parkedEnvelopes.clear();
	for (auto &[seq, pending] : _state.pendingInbound) {
		WipeAndClear(pending.object);
		WipeAndClear(pending.sealed);
	}
	_state.pendingInbound.clear();
	wipePendingUploads();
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
	WipeAndClear(_state.keyHash);
	wipeOutbox();
	for (auto &record : _history) {
		scrubRecordMedia(record);
		WipeRecord(record);
	}
	_history.clear();
	wipeSearchSlots();
}

InboundAdmission Chat::handleEncrypted(
		const QByteArray &data,
		TimeId date,
		const EnvelopeFile &file) {
	return processEnvelope({ data, date, file }, true);
}

InboundAdmission Chat::processEnvelope(
	ParkedEnvelope &&envelope,
	bool allowPark) {
	const auto &data = envelope.data;
	const auto date = envelope.date;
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
				envelope.file,
				fingerprint,
				sealed);
			if (admission == InboundAdmission::Accepted
				&& _state.keyFingerprint == fingerprint) {
				++_state.keyInCount;
				maybeDropOldKey();
				persist();
			}
		}
	} else if (!_state.oldKey.isEmpty()
		&& fingerprint == _state.oldKeyFingerprint) {
		if (auto decrypted = tryDecrypt(_state.oldKey, sealed)) {
			admission = handleDecrypted(
				base::take(decrypted->object),
				date,
				decrypted->version,
				envelope.file,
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
			adoptRekeyKey();
			maybeSendNoop();
			admission = handleDecrypted(
				base::take(decrypted->object),
				date,
				decrypted->version,
				envelope.file,
				fingerprint,
				sealed);
			if (admission == InboundAdmission::Accepted
				&& _state.keyFingerprint == fingerprint) {
				++_state.keyInCount;
				maybeDropOldKey();
				persist();
			}
		}
	} else if (allowPark) {
		if (_unknownKeyParked.size() >= kMaxUnknownKeyParked) {
			_unknownKeyParked.erase(begin(_unknownKeyParked));
		}
		LOG(
			("SecretChats Info: unknown key fingerprint in chat "
				"%1, parked."
			).arg(_state.rawId));
		_unknownKeyParked.push_back(std::move(envelope));
	} else {
		LOG(("SecretChats Error: unknown key fingerprint in chat %1."
			).arg(_state.rawId));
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

void Chat::retryUnknownKeyParked() {
	for (auto &envelope : base::take(_unknownKeyParked)) {
		processEnvelope(std::move(envelope), false);
	}
}

void Chat::maybeDropOldKey() {
	if (_state.oldKey.isEmpty() || !_state.pendingInbound.empty()) {
		return;
	}
	LOG(("SecretChats Info: dropped the old key in chat %1."
		).arg(_state.rawId));
	WipeAndClear(_state.oldKey);
	_state.oldKeyFingerprint = 0;
	persist();
}

void Chat::processParked() {
	if (_parkedEnvelopes.empty()) {
		return;
	}
	for (auto &envelope : base::take(_parkedEnvelopes)) {
		processEnvelope(std::move(envelope), true);
	}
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
			fields.vaction().match(
				[&](
					const NotifyLayerAction
						&
					data) {
				processInbound({
					.object = std::move(object),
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
			return InboundAdmission::Accepted;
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
		failAndDiscard(u"Bad seq_no parity."_q);
		return InboundAdmission::Accepted;
	} else if (inSeqNo < 0 || outSeqNo < 0) {
		failAndDiscard(u"Negative seq_no."_q);
		return InboundAdmission::Accepted;
	}
	const auto inRaw = inSeqNo / 2;
	const auto outRaw = outSeqNo / 2;
	if (outRaw < _state.inSeqNo) {
		DEBUG_LOG(("SecretChats Info: dropping old seq %1 in chat %2."
			).arg(
				outRaw
			).arg(_state.rawId));
		return InboundAdmission::Accepted;
	} else if (inRaw < _state.hisInSeqNo) {
		failAndDiscard(u"in_seq_no is not monotonic."_q);
		return InboundAdmission::Accepted;
	} else if (inRaw > _state.outSeqNo) {
		failAndDiscard(u"in_seq_no is bigger than my out count."_q);
		return InboundAdmission::Accepted;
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
			failAndDiscard(u"Pending queue overflow."_q);
			return InboundAdmission::Accepted;
		}
		LOG(("SecretChats Info: gap %1..%2 in chat %3, queued."
			).arg(
				_state.inSeqNo
			).arg(
				outRaw
			).arg(_state.rawId));
		maybeServeEarlyResend(message);
		const auto requestTill = outRaw - 1;
		if (requestTill > _state.resendRequestedTill) {
			requestResend(
				std::max(
					_state.inSeqNo,
					_state.resendRequestedTill + 1),
				requestTill);
			_state.resendRequestedTill = requestTill;
		}
		WipeAndClear(message.object);
		_state.pendingInbound[outRaw] = std::move(message);
		const auto saved = persist();
		if (!saved) {
			LOG(("SecretChats Error: gap envelope persistence "
				"refused."));
		}
		return InboundAdmission::RetryStorage;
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
		if (!decryptPending(i->second)) {
			LOG(
				("SecretChats Error: could not decrypt "
					"queued message %1 "
				"in chat %2.").arg(
				i->first).arg(
				_state.rawId));
			return;
		}
		auto next = i->second;
		if (processInbound(std::move(next))
			== InboundAdmission::RetryStorage) {
			return;
		}
		_state.pendingInbound.erase(i);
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
			failAndDiscard(
				u"in_seq_no decreased along the stream."_q);
			return InboundAdmission::Accepted;
		}
		ackHisInSeqNo(message.ack);
	}
	if (!applyInbound(message)) {
		LOG(
			("SecretChats Error: not accepting a message in chat "
				"%1: its "
			"record did not reach the disk.").arg(_state.rawId));
		return InboundAdmission::RetryStorage;
	}
	if (message.seq >= 0) {
		++_state.inSeqNo;
		if (message.version == 2 && _state.mtprotoV2Watermark < 0) {
			_state.mtprotoV2Watermark = message.seq;
		}
	}

	persist();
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
	if (!applyInbound(
		{
			.object = QByteArray(
				reinterpret_cast<const char*>(
					serialized.constData()),
				serialized.size() * sizeof(mtpPrime)),
			.date = base::unixtime::now(),
		})) {
		return;
	}
	persist();
}

bool Chat::applyInbound(const PendingInbound &message) {
	const auto primes = PrimesView(message.object);
	auto from = primes.data();
	const auto end = from + primes.size();
	auto parsed = SecretApi::MTPDecryptedMessage();
	if (!parsed.read(from, end)) {
		LOG(("SecretChats Error: could not parse content in chat %1."
			).arg(_state.rawId));
		return true;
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
		applied = applyInboundAction(
			message,
			data.vrandom_id().v,
			data.vaction());
	}, [&](const SecretApi::MTPDdecryptedMessageService8 &data) {
		applied = applyInboundAction(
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
	if (text.size() > kMaxInboundTextLength) {
		LOG(("SecretChats Error: dropped an over-long message in "
			"chat %1."
			).arg(_state.rawId));
		return true;
	}
	using SecretApi::mtpc_decryptedMessageMediaEmpty;
	using SecretApi::mtpc_decryptedMessageMediaWebPage;
	const auto textOnly = media
		&& ((media->type() == mtpc_decryptedMessageMediaEmpty)
			|| (media->type()
				== mtpc_decryptedMessageMediaWebPage));
	if (!media || textOnly) {
		return applyInboundText(
			message,
			randomId,
			ttl,
			text,
			entities,
			viaBotName,
			replyToRandomId);
	}
	return applyInboundMedia(
		message,
		randomId,
		ttl,
		text,
		entities,
		viaBotName,
		*media,
		groupedId,
		replyToRandomId);
}

bool Chat::applyInboundText(
		const PendingInbound &message,
		uint64 randomId,
		int32 ttl,
		const QString &text,
		const QVector<SecretApi::MTPMessageEntity> &entities,
		const QString &viaBotName,
		uint64 replyToRandomId) {
	if (text.isEmpty()) {
		return true;
	} else if (!rememberRandomId(randomId)) {
		LOG(("SecretChats Info: duplicate random_id in chat %1."
			).arg(_state.rawId));
		return true;
	}
	const auto msgId = ++_state.lastMsgId;
	if (!addTextMessage(
			msgId,
			randomId,
			false,
			true,
			std::clamp(ttl, 0, kMaxTtl),
			message.date,
			text,
			entities,
			viaBotName,
			replyToRandomId)) {
		_seenRandomIds.erase(randomId);
		return false;
	}
	return true;
}

bool Chat::addTextMessage(
		int64 msgId,
		uint64 randomId,
		bool out,
		bool unread,
		int32 ttl,
		TimeId date,
		const QString &text,
		const QVector<SecretApi::MTPMessageEntity> &entities,
		const QString &viaBotName,
		uint64 replyToRandomId) {
	rememberItem(randomId, msgId);
	_history.push_back({
		.msgId = msgId,
		.randomId = randomId,
		.out = out,
		.unread = unread,
		.ttl = ttl,
		.date = date,
		.text = text,
		.entitiesTl = SerializeEntities(entities),
		.replyToRandomId = replyToRandomId,
		.viaBotName = viaBotName,
	});
	if (!logAppend(_history.back())) {
		dropSendingMedia(msgId);
		return false;
	}
	if (arrivalWindowed()) {
		materializeArrived(int(_history.size()) - 1);
		return true;
	}
	const auto &record = _history.back();
	const auto replyTo = recordReplyTo(record);
	history()->addNewLocalMessage(
		{
			.id = MsgId(msgId),
			.flags = MessageFlag::HasFromId
				| (replyTo
					? MessageFlag::HasReplyInfo
					: MessageFlag())
				| (out
					? NewMessageFlags(_peer)
					: MessageFlags(
					MessageFlag::ClientSideUnread)),
			.from = out ? session().userPeerId() : user()->id,
			.replyTo = replyTo,
			.date = date,
			.viaBotName = viaBotName,
		},
		TextWithEntities{
			text,
			RecordEntities(&session(), record, text),
		},
		MTP_messageMediaEmpty());
	return true;
}

uint64 Chat::replyRandomIdFor(MsgId replyTo) const {
	if (!replyTo) {
		return 0;
	}
	const auto i = ranges::find(
		_history,
		replyTo.bare,
		&HistoryRecord::msgId);
	return (i != end(_history)) ? i->randomId : 0;
}

FullReplyTo Chat::recordReplyTo(const HistoryRecord &record) const {
	if (!record.replyToRandomId) {
		return {};
	}
	const auto i = _randomIdToMsgId.find(record.replyToRandomId);
	if (i == end(_randomIdToMsgId)) {
		return {};
	}
	const auto id = FullMsgId(_peer->id, MsgId(i->second));
	if (!session().data().message(id)) {
		return {};
	}
	return { .messageId = id };
}

void Chat::indexRandomIds() {
	for (const auto &record : _history) {
		if (record.ttlChange || record.screenshot) {
			continue;
		}
		_randomIdToMsgId[record.randomId] = record.msgId;
		rememberRandomId(record.randomId);
	}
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
		const MTPMessageMedia &previewMedia,
		DocumentData *previewDocument) {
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
	if (previewDocument) {
		history()->addNewLocalMessage(
			std::move(fields),
			previewDocument,
			shownCaption);
	} else {
		history()->addNewLocalMessage(
			std::move(fields),
			shownCaption,
			previewMedia);
	}
}

void Chat::materializeOlderRange(int from, int tillExclusive) {
	ensurePayloads(from, tillExclusive - 1);
	auto items = std::vector<not_null<HistoryItem*>>();
	items.reserve(tillExclusive - from);
	for (auto i = from; i < tillExclusive; ++i) {
		Assert(!itemExistsAt(i));
		if (const auto item = createMaterializedItem(_history[i])) {
			items.push_back(not_null<HistoryItem*>(item));
		}
	}
	history()->addCreatedOlderLocalSlice(items);
}

void Chat::refreshWindowReplies() {
	const auto total = int(_history.size());
	const auto refreshRange = [&](int from, int till) {
		for (auto i = std::max(from, 0); i <= till; ++i) {
			const auto &record = _history[i];
			if (!record.replyToRandomId) {
				continue;
			}
			const auto item = session().data().message(
				_peer->id,
				MsgId(record.msgId));
			if (!item) {
				continue;
			}
			if (const auto reply = item->Get<
				HistoryMessageReply>()) {
				if (!reply->resolvedMessage
					&& reply->messageId()
					&& session().data().message(
						_peer->id,
						reply->messageId())) {
					reply->updateData(item, true);
				}
				continue;
			}
			if (const auto replyTo = recordReplyTo(record)) {
				item->applyReplyTo(replyTo.messageId.msg);
			}
		}
	};
	if (_windowLo >= 0) {
		refreshRange(_windowLo, std::min(_windowHi, total - 1));
	}
	const auto suffix = materializedSuffixLo();
	if (suffix < total) {
		refreshRange(suffix, total - 1);
	}
}

void Chat::scheduleTtlCheck() {
	auto nearest = TimeId(0);
	const auto now = base::unixtime::now();
	for (const auto &record : _history) {
		if (record.destroyAt > 0
			&& (!nearest || record.destroyAt < nearest)) {
			nearest = record.destroyAt;
		}
	}
	if (!nearest) {
		_ttlTimer.cancel();
		return;
	}
	_ttlTimer.callOnce(TtlCheckDelay(nearest, now));
}

void Chat::applyHistoryCounts() {
	const auto history = this->history();
	const auto count = ranges::count_if(
		_history,
		[](const HistoryRecord &record) { return record.unread; });
	const auto unread = int(count);
	history->setUnreadCount(unread);
	if (_state.outboxReadTillId > 0) {
		history->outboxRead(MsgId(_state.outboxReadTillId));
	}
}

bool Chat::logAppend(HistoryRecord &record) {
	invalidateSearchCache();
	record.payloadLoaded = true;
	record.payloadSealed = true;
	RefreshMediaFlags(record);
	auto plain = SerializePayload(record);
	const auto location = _owner->writeHistoryPayload(
		id(),
		record.msgId,
		plain,
		false);
	WipeAndClear(plain);
	if (!location) {
		LOG(("SecretChats Error: could not append the payload of "
			"record %1."
			).arg(record.msgId));
		return false;
	}
	record.payloadOffset = location->offset;
	record.payloadSeq = location->seq;
	record.payloadMac = location->mac;
	if (!SearchInjectPoint("payload-slot")) {
		writeSearchSlot(record);
	}
	if (!SearchInjectPoint("slot-head")
		&& !writeHead(record)) {
		LOG(("SecretChats Error: could not append the head of record "
			"%1."
			).arg(record.msgId));
		return false;
	}
	return true;
}

void Chat::logUpdate(const HistoryRecord &record) {
	(void)writeHead(record);
}

void Chat::logUpdatePayload(HistoryRecord &record) {
	writeRecord(record, true);
}

void Chat::logRemove(int64 msgId) {
	removeRecordStorage(msgId);
	dropSearchSlot(msgId);
	invalidateSearchCache();
}

bool Chat::logClear() {
	const auto result = _owner->clearHistory(id());
	clearSearchSlotsLocal();
	return result;
}

void Chat::restoreOutbox() {
	auto payloads = _owner->loadOutbox(id());
	if (!payloads.empty()) {
		_state.outbox.clear();
		_state.outbox.reserve(payloads.size());
		for (const auto &payload : payloads) {
			if (auto op = DeserializeOutboxOp(payload)) {
				_state.outbox.push_back(std::move(*op));
			}
		}
	} else if (!_state.outbox.empty()) {
		for (const auto &op : _state.outbox) {
			(void)outboxLogAppend(op);
		}
		persist();
	}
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

void Chat::outboxLogUpdate(const OutboxOp &op) {
	(void)_owner->logOutbox(
		id(),
		{
			.type = Storage::details::SecretChatLogOp::Type::
				Update,
			.key = qint64(op.randomId),
			.payload = SerializeOutboxOp(op),
		});
}

void Chat::outboxLogRemove(uint64 randomId) {
	(void)_owner->logOutbox(
		id(),
		{
			.type = Storage::details::SecretChatLogOp::Type::
				Remove,
			.key = qint64(randomId),
		});
}

void Chat::outboxLogClear() {
	(void)_owner->logOutbox(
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
		_owner->setFileExpiration(record.file.id, destroyAt);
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
	scheduleTtlCheck();
}

HistoryItem *Chat::itemByRandomId(uint64 randomId) const {
	const auto i = _randomIdToMsgId.find(randomId);
	return (i != end(_randomIdToMsgId))
		? session().data().message(_peer->id, MsgId(i->second))
		: nullptr;
}

bool Chat::hasSeenRandomId(uint64 randomId) const {
	return _seenRandomIds.contains(randomId)
		|| _olderSeenRandomIds.contains(randomId);
}

bool Chat::rememberRandomId(uint64 randomId) {
	if (hasSeenRandomId(randomId)) {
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
		if (hasSeenRandomId(randomId)) {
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
	action.match([&](
			const NotifyLayerAction
				&data) {
		if (data.vlayer().v > _state.hisLayer) {
			_state.hisLayer = data.vlayer().v;
			syncPeer();
		}
	},
		[&](const SecretApi::MTPDdecryptedMessageActionResend &data) {
		serveResend(data.vstart_seq_no().v, data.vend_seq_no().v);
	}, [&](
		const SecretApi::MTPDdecryptedMessageActionSetMessageTTL
			&data) {
		if (data.vttl_seconds().v >= 0) {
			applyTTL(false, data.vttl_seconds().v, message.date);
		}
	}, [&](const SecretApi::MTPDdecryptedMessageActionDeleteMessages
		&data) {
		applyDeleteMessages(data.vrandom_ids().v);
	}, [&](const SecretApi::MTPDdecryptedMessageActionFlushHistory &) {
		applyFlushHistory();
	}, [&](const SecretApi::MTPDdecryptedMessageActionRequestKey &data) {
		applyRekeyRequest(data.vexchange_id().v, qba(data.vg_a()));
	}, [&](const SecretApi::MTPDdecryptedMessageActionAcceptKey &data) {
		applyRekeyAccept(
			data.vexchange_id().v,
			qba(data.vg_b()),
			uint64(data.vkey_fingerprint().v));
	}, [&](const SecretApi::MTPDdecryptedMessageActionCommitKey &data) {
		applyRekeyCommit(
			data.vexchange_id().v,
			uint64(data.vkey_fingerprint().v));
	}, [&](const SecretApi::MTPDdecryptedMessageActionAbortKey &data) {
		applyRekeyAbort(data.vexchange_id().v);
	}, [&](
			const SecretApi::
				MTPDdecryptedMessageActionScreenshotMessages
				&) {
		addScreenshotMessage(++_state.lastMsgId, message.date);
	}, [&](
		const SecretApi::MTPDdecryptedMessageActionReadMessages
			&data) {
		applyContentRead(data.vrandom_ids().v);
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

void Chat::applyFlushHistory() {
	(void)clearMaterializedHistory();
}

const HistoryRecord *Chat::newestInboundRecord() const {
	auto result = (const HistoryRecord*)nullptr;
	for (const auto &record : _history) {
		if (!record.out && (!result || record.date >= result->date)) {
			result = &record;
		}
	}
	return result;
}

void Chat::readHistory() {
	if (const auto record = newestInboundRecord()) {
		readUpToDate(record->date, MsgId(record->msgId));
	}
}

void Chat::readHistoryTill(not_null<HistoryItem*> till) {
	readUpToDate(till->date(), till->id);
}

bool Chat::isCovered(const HistoryRecord &record) const {
	if (record.ttl <= 0 || record.mediaTl.isEmpty()) {
		return false;
	}
	const auto media = ParseMedia(record.mediaTl);
	return media && CoveredMedia(*media, record.ttl);
}

bool Chat::countdownOnOpen(const HistoryRecord &record) const {
	if (record.ttl <= 0 || record.mediaTl.isEmpty()) {
		return false;
	}
	const auto media = ParseMedia(record.mediaTl);
	return media && CountdownOnOpen(*media, record.ttl);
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
	const auto liveDocument = view ? view->document() : nullptr;
	const auto livePhoto = view ? view->photo() : nullptr;
	const auto envelopeDocument = record.file.valid()
		? data.document(record.file.id).get()
		: nullptr;
	const auto envelopePhoto = record.file.valid()
		? data.photo(record.file.id).get()
		: nullptr;

	if (cache && record.file.valid()) {
		const auto location = StorageFileLocation(
			record.file.dcId,
			session().userId(),
			MTP_inputEncryptedFileLocation(
				MTP_long(record.file.id),
				MTP_long(record.file.accessHash)));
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
		livePhoto->clearLocalCache();
	}
	if (envelopePhoto && envelopePhoto != livePhoto) {
		envelopePhoto->cancel();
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
		_owner->releaseFileSecret(record.file.id);
	}
}

bool Chat::mediaCovered(MsgId msgId) const {
	const auto i = ranges::find(
		_history,
		msgId.bare,
		&HistoryRecord::msgId);
	if (i == end(_history)) {
		return false;
	}
	if (ExpiredAt(i->destroyAt, base::unixtime::now())) {
		return true;
	}
	const_cast<Chat*>(this)->ensurePayloadAt(int(i - begin(_history)));
	return isCovered(*i);
}

int32 Chat::mediaTtl(MsgId msgId) const {
	const auto i = ranges::find(
		_history,
		msgId.bare,
		&HistoryRecord::msgId);
	return (i != end(_history)) ? i->ttl : 0;
}

void Chat::openTimedMedia(MsgId msgId) {
	const auto i = ranges::find(
		_history,
		msgId.bare,
		&HistoryRecord::msgId);
	if (i != end(_history)
		&& !ExpiredAt(
		i->destroyAt,
		base::unixtime::now())) {
		ensurePayloadAt(int(i - begin(_history)));
	}
	if (i == end(_history)
		|| ExpiredAt(i->destroyAt, base::unixtime::now())
		|| i->out
		|| i->ttl <= 0
		|| i->destroyAt
		|| i->mediaTl.isEmpty()) {
		return;
	}
	startDestroyCountdown(*i, base::unixtime::now() + i->ttl);
	logUpdate(*i);
	if (_state.state == State::Ready) {
		sendServiceAction(
			SecretApi::MTP_decryptedMessageActionReadMessages(
			MTP_vector<MTPlong>(
				QVector<MTPlong>{ MTP_long(
				i->randomId) })));
	}
}

void Chat::applyContentRead(const QVector<MTPlong> &randomIds) {
	const auto now = base::unixtime::now();
	for (const auto &randomId : randomIds) {
		const auto i = ranges::find(
			_history,
			uint64(randomId.v),
			&HistoryRecord::randomId);
		if (i != end(_history)
			&& i->out
			&& !i->ttlChange
			&& i->ttl > 0
			&& !i->destroyAt) {
			startDestroyCountdown(*i, now + i->ttl);
			logUpdate(*i);
		}
	}
}

void Chat::readUpToDate(TimeId maxDate, MsgId tillId) {
	auto till = tillId ? tillId.bare : int64(0);
	if (!till) {
		for (const auto &record : _history) {
			if (!record.out
				&& !record.ttlChange
				&& !record.screenshot
				&& (record.date <= maxDate)) {
				till = std::max(till, record.msgId);
			}
		}
	}
	const auto newTill = std::max(_state.inboxReadTillId, till);
	if (newTill > _state.inboxReadTillId) {
		_state.inboxReadTillId = newTill;
		_state.inboxReadKnown = true;
		persist();
		updateUnreadFlags();
		const auto now = base::unixtime::now();
		auto indexes = std::vector<int>();
		for (auto i = 0; i != int(_history.size()); ++i) {
			const auto &record = _history[i];
			if (record.out
				|| record.ttlChange
				|| record.screenshot
				|| record.msgId > newTill
				|| record.ttl <= 0
				|| record.destroyAt) {
				continue;
			}
			indexes.push_back(i);
		}
		auto wasLoaded = std::vector<char>(indexes.size(), 0);
		for (auto j = 0; j != int(indexes.size()); ++j) {
			wasLoaded[j]
				= _history[indexes[j]].payloadLoaded ? 1 : 0;
		}
		ensurePayloadsAt(indexes);
		for (auto j = 0; j != int(indexes.size()); ++j) {
			auto &record = _history[indexes[j]];
			if (countdownOnOpen(record)) {
				continue;
			}
			startDestroyCountdown(record, now + record.ttl);
			logUpdate(record);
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
	const auto count = ranges::count_if(
		_history,
		[](const HistoryRecord &record) { return record.unread; });
	const auto remaining = int(count);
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
		history->setUnreadCount(remaining);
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

void Chat::applyMessagesRead(TimeId maxDate) {
	auto readTillId = int64(0);
	const auto now = base::unixtime::now();
	for (auto i = 0; i != int(_history.size()); ++i) {
		auto &record = _history[i];
		if (!record.out || record.date > maxDate) {
			continue;
		}
		if (record.msgId > readTillId) {
			readTillId = record.msgId;
		}
		if (record.ttlChange || record.ttl <= 0 || record.destroyAt) {
			continue;
		}
		ensurePayloadAt(i);
		if (peerReportsOpen(record)) {
			continue;
		}
		startDestroyCountdown(record, now + record.ttl);
		logUpdate(record);
	}
	if (readTillId > _state.outboxReadTillId) {
		_state.outboxReadTillId = readTillId;
		persist();
		if (const auto history = session().data().historyLoaded(
			_peer)) {
			history->outboxRead(MsgId(readTillId));
		}
	}
}

void Chat::requestResend(int32 fromRaw, int32 tillRaw) {
	Expects(fromRaw <= tillRaw);

	LOG(("SecretChats Info: requesting resend %1..%2 in chat %3."
		).arg(
			fromRaw
		).arg(
			tillRaw
		).arg(_state.rawId));
	sendServiceAction(
		SecretApi::MTP_decryptedMessageActionResend(
			MTP_int(2 * fromRaw + xIn()),
			MTP_int(2 * tillRaw + xIn())));
}

void Chat::serveResend(int32 startWire, int32 endWire) {
	const auto parity = 1 - xIn();
	if ((startWire % 2) != parity
		|| (endWire % 2) != parity
		|| startWire > endWire
		|| startWire < 0) {
		failAndDiscard(u"Bad resend request bounds."_q);
		return;
	}
	const auto fromRaw = startWire / 2;
	const auto tillRaw = endWire / 2;
	if (tillRaw - fromRaw >= 1000) {
		failAndDiscard(u"Too large resend request."_q);
		return;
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
		return;
	}
	LOG(("SecretChats Info: serving resend %1..%2 in chat %3."
		).arg(
			fromRaw
		).arg(
			tillRaw
		).arg(_state.rawId));
	for (auto seq = fromRaw; seq <= tillRaw; ++seq) {
		const auto i = ranges::find(
			_state.outbox,
			seq,
			&OutboxOp::seq);
		if (i == end(_state.outbox)) {
			failAndDiscard(u"Cannot serve a resend request."_q);
			return;
		}
		sendOp(*i);
	}
}

void Chat::maybeServeEarlyResend(const PendingInbound &message) {
	const auto primes = PrimesView(message.object);
	auto from = primes.data();
	const auto end = from + primes.size();
	auto parsed = SecretApi::MTPDecryptedMessage();
	if (!parsed.read(from, end)) {
		return;
	}
	parsed.match(
		[&](const SecretApi::MTPDdecryptedMessageService &data) {
		data.vaction().match([&](
				const SecretApi::
					MTPDdecryptedMessageActionResend
					&) {
			applyInboundAction(
				message,
				data.vrandom_id().v,
				data.vaction());
		}, [](const auto &) {
		});
	},
		[](const auto &) {
	});
}

void Chat::ackHisInSeqNo(int32 hisInSeqNo) {
	if (hisInSeqNo <= _state.hisInSeqNo) {
		return;
	}
	_state.hisInSeqNo = hisInSeqNo;

	for (auto i = begin(_state.outbox); i != end(_state.outbox);) {
		if (i->sent && i->seq < hisInSeqNo) {
			outboxLogRemove(i->randomId);
			_sendRetries.remove(i->randomId);
			bytes::set_with_const(
				bytes::make_detached_span(i->wrapper),
				gsl::byte());
			i = _state.outbox.erase(i);
		} else {
			++i;
		}
	}
}

void Chat::applyDiscarded(const MTPDencryptedChatDiscarded &data) {
	markClosed();
}

void Chat::markClosed() {
	if (_state.state == State::Closed) {
		return;
	}
	_state.state = State::Closed;
	_state.discardPending = false;
	wipeKeys();
	clearHandshake();
	wipeOutbox();
	persist();
	syncPeer();
}

void Chat::discard(bool deleteHistory) {
	if (_state.state == State::Closed) {
		return;
	}
	_state.state = State::Closed;
	_state.discardPending = true;
	_state.discardWithHistory = deleteHistory;
	wipeKeys();
	clearHandshake();
	wipeOutbox();
	persist();
	syncPeer();
	sendDiscard();
}

void Chat::failAndDiscard(const QString &reason) {
	LOG(("SecretChats Error: chat %1 failed: %2"
		).arg(
			_state.rawId
		).arg(reason));
	discard(false);
}

void Chat::abortLostUpdates() {
	if (_state.state != State::Closed) {
		failAndDiscard(
			u"Lost encrypted updates (difference too long)."_q);
	}
}

void Chat::sendDiscard() {
	using Flag = MTPmessages_DiscardEncryption::Flag;
	_api.request(
		MTPmessages_DiscardEncryption(
			MTP_flags(_state.discardWithHistory
				? Flag::f_delete_history
				: Flag(0)),
			MTP_int(_state.rawId)
		)).done([=] {
		_state.discardPending = false;
		persist();
	}).fail([=](const MTP::Error &error) {
		LOG(("SecretChats Error: discardEncryption for %1 failed: %2."
			).arg(
				_state.rawId
			).arg(error.type()));
		_state.discardPending = false;
		persist();
	}).send();
}

void Chat::checkStillExists() {
	_api.request(
		MTPmessages_SetEncryptedTyping(
			MTP_inputEncryptedChat(
				MTP_int(_state.rawId),
				MTP_long(_state.accessHash)),
			MTP_boolFalse()
		)).fail([=](const MTP::Error &error) {
		LOG(("SecretChats Info: existence check for %1 failed: %2."
			).arg(
				_state.rawId
			).arg(error.type()));
		if (error.type() == u"CHAT_ID_INVALID"_q
			|| error.type() == u"ENCRYPTION_ID_INVALID"_q
			|| error.type() == u"ENCRYPTION_DECLINED"_q) {
			markClosed();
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
			MTP_bool(typing))).send();
}

void Chat::applyTyping() {
	session().data().sendActionManager().registerFor(
		history(),
		MsgId(0),
		user(),
		MTP_sendMessageTypingAction(),
		base::unixtime::now());
}

} // namespace SecretChats
