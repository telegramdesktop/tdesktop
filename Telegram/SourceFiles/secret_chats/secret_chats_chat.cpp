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
#include "media/player/media_player_instance.h"
#include "mtproto/mtproto_dh_utils.h"
#include "secret_chats/secret_chats_chat_helpers.h"
#include "secret_chats/secret_chats_encryption.h"
#include "secret_chats/secret_chats_entities.h"
#include "secret_chats/secret_chats_instance.h"
#include "secret_chats/secret_chats_lifetime.h"
#include "secret_chats/secret_chats_media.h"
#include "secret_chats/secret_chats_outbox_revoke.h"
#include "secret_chats/secret_chats_search_text.h"
#include "secret_scheme.h"
#include "storage/details/storage_secret_chat_records.h"
#include "storage/file_upload.h"
#include "storage/storage_account.h"
#include "ui/text/format_values.h"


namespace SecretChats {

using AbortKeyAction = SecretApi::MTPDdecryptedMessageActionAbortKey;
using AcceptKeyAction = SecretApi::MTPDdecryptedMessageActionAcceptKey;
using CommitKeyAction = SecretApi::MTPDdecryptedMessageActionCommitKey;
using RequestKeyAction = SecretApi::MTPDdecryptedMessageActionRequestKey;

namespace {

using ChatHelpers::BuildWrapper;
using ChatHelpers::RecordEntities;


constexpr auto kSeenRandomIdsLimit = 8192;
constexpr auto kMaxInboundTextLength = 64 * 1024;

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
	_ttlTimer.setCallback([=] {
		post([=] { return destroyExpiredRecords(); });
	});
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

Task<> Chat::initialize() {
	co_await loadHistoryRecords();
	co_await materializeStartupItems();
	co_await scheduleTtlCheck();
}

bool Chat::post(FnMut<Task<>()> action, size_t bytes) {
	const auto queued = _owner->postControl(
		[
		weak = base::make_weak(this),
		action = std::move(action)
	]() mutable -> Task<> {
		if (weak) {
			co_await action();
		}
	},
		bytes);
	if (!queued) {
		_retryResume = true;
		_owner->scheduleChatStorageRetry(id());
	}
	return queued;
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
	using Flag = MTPDpeerNotifySettings::Flag;
	auto flags = MTPDpeerNotifySettings::Flags();
	if (_state.notifyKnown && _state.notifyMuteUntil) {
		flags |= Flag::f_mute_until;
	}
	if (_state.notifyKnown && _state.notifySound) {
		flags |= Flag::f_other_sound;
	}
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
		&& _ttlScheduler.canRetry(base::unixtime::now())) {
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

Task<> Chat::resume() {
	const auto retry = [&] {
		const auto delay = _resumeRetryDelay;
		_resumeRetryDelay = std::min(_resumeRetryDelay * 2, 30000);
		base::call_delayed(
			delay,
			[weak = base::make_weak(this)] {
				if (!weak) {
					return;
				}
				const auto state = weak->_state.state;
				if (state == State::Ready) {
					weak->post([=] { return weak->resume(); });
				}
			});
	};
	switch (_state.state) {
	case State::Requesting: sendRequest(); break;
	case State::Waiting: break;
	case State::Accepting: co_await sendAccept(); break;
	case State::Ready:
		if (_state.rekeyState == RekeyState::Committing) {
			if (!co_await commitProtocolState([&]() -> Task<bool> {
				finishRekeyCommit();
				co_return true;
			})) {
				retry();
				co_return;
			}
		} else if (_state.rekeyState == RekeyState::Accepting) {
			continueRekeyAccept();
		}
		_resumeRetryDelay = 1000;
		checkStillExists();
		co_await resendUnsent();
		co_await inbound().drain();
		co_await announceLayerIfNeeded();
		co_await maybeRekey();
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
				weak->post([=] { return weak->apply(result); });
			}).fail([weak = base::make_weak(this)](const MTP::Error &error) {
		if (!weak) {
			return;
		}
		LOG(("SecretChats Error: requestEncryption for %1 failed: %2."
			).arg(
				weak->_state.rawId)
			.arg(error.type()));

		weak->post([=]() -> Task<> {
			if (weak->_state.state == State::Requesting
				|| weak->_state.state == State::Waiting) {
				co_await weak->applyDiscarded(false);
			}
		});
	}).send();
}

Task<> Chat::sendAccept() {
	Expects(_state.state == State::Accepting);
	Expects(_state.key.size() == kKeySize);

	if (!co_await persist()) {
		base::call_delayed(
			1000,
			[weak = base::make_weak(this)] {
			if (weak && weak->_state.state == State::Accepting) {
				weak->post([=]() -> Task<> {
					if (weak->_state.state == State::Accepting) {
						co_await weak->sendAccept();
					}
				});
			}
		});
		co_return;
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
				weak->post([=] { return weak->apply(result); });
			}).fail([weak = base::make_weak(this)](const MTP::Error &error) {
		if (!weak) {
			return;
		}
		const auto accepted
			= error.type() == u"ENCRYPTION_ALREADY_ACCEPTED"_q;
		weak->post([=]() -> Task<> {
			if (weak->_state.state != State::Accepting) {
				co_return;
			}
			if (accepted) {
				if (!co_await weak->becomeReady(weak->_state)) {
					weak->_retryResume = true;
					weak->_owner->scheduleChatStorageRetry(weak->id());
				}
			} else {
				co_await weak->applyDiscarded(false);
			}
		});
	}).send();
}

Task<> Chat::apply(const MTPEncryptedChat &chat) {
	auto saved = true;
	co_await chat.match([&](const MTPDencryptedChatWaiting &data) -> Task<> {
		if (!_pendingHandshake
			|| _pendingHandshake->type() != mtpc_encryptedChat) {
			saved = co_await applyWaiting(data);
		}
	}, [&](const MTPDencryptedChat &data) -> Task<> {
		saved = co_await applyReady(data);
	}, [&](const MTPDencryptedChatDiscarded &data) -> Task<> {
		if (data.vid().v == rawId()) {
			co_await applyDiscarded(data.is_history_deleted());
		}
	}, [&](const MTPDencryptedChatRequested &data) -> Task<> {
		LOG(("SecretChats Error: "
			"got encryptedChatRequested for existing chat %1."
			).arg(_state.rawId));
		co_return;
	}, [&](const MTPDencryptedChatEmpty &data) -> Task<> {
		co_return;
	});
	if (!saved) {
		_pendingHandshake = chat;
		_owner->scheduleChatStorageRetry(id());
	}
}

Task<bool> Chat::applyWaiting(const MTPDencryptedChatWaiting &data) {
	if (_state.state != State::Requesting
		&& _state.state != State::Waiting) {
		co_return true;
	}
	auto state = _state;
	const auto wipe = gsl::finally([&] { WipeState(state); });
	state.accessHash = data.vaccess_hash().v;
	state.date = data.vdate().v;
	state.state = State::Waiting;
	if (!co_await _owner->saveState(state)) {
		co_return false;
	}
	std::swap(_state, state);
	_pendingHandshake.reset();
	syncPeer();
	co_return true;
}

Task<bool> Chat::applyReady(const MTPDencryptedChat &data) {
	if (_state.state == State::Closed) {
		co_return true;
	} else if (_state.state == State::Ready) {
		if (!_state.inSeqNo
			&& _state.keyFingerprint != uint64(
				data.vkey_fingerprint().v)) {
			co_return co_await failAndDiscard(
				u"Committed key fingerprint mismatch."_q)
				== InboundAdmission::Accepted;
		}
		co_return true;
	}
	auto state = _state;
	const auto wipe = gsl::finally([&] { WipeState(state); });
	state.accessHash = data.vaccess_hash().v;
	if (state.out) {
		const auto gb = bytes::make_span(data.vg_a_or_b().v);
		auto computed = MTP::CreateAuthKey(
			gb,
			bytes::make_span(state.exponent),
			bytes::make_span(state.dhPrime));
		if (computed.empty()) {
			co_return co_await failAndDiscard(u"Bad g_b in encryptedChat."_q)
				== InboundAdmission::Accepted;
		}
		state.key = LeftPaddedKey(std::move(computed));
		state.keyFingerprint = KeyFingerprint(bytes::make_span(state.key));
	}
	if (state.keyFingerprint != uint64(data.vkey_fingerprint().v)) {
		co_return co_await failAndDiscard(u"Key fingerprint mismatch."_q)
			== InboundAdmission::Accepted;
	}
	co_return co_await becomeReady(std::move(state));
}

Task<bool> Chat::becomeReady(ChatState state) {
	Expects(state.key.size() == kKeySize);

	const auto wipe = gsl::finally([&] { WipeState(state); });
	state.state = State::Ready;
	state.myLayer = 0;
	state.keyHash = KeyVisualizationHash(bytes::make_span(state.key));
	Rekey::ResetUsage(state, base::unixtime::now());
	WipeAndClear(state.exponent);
	WipeAndClear(state.gaOrB);
	if (!co_await _owner->saveState(state)) {
		co_return false;
	}
	std::swap(_state, state);
	_pendingHandshake.reset();
	syncPeer();

	LOG(("SecretChats Info: chat %1 is ready, key fingerprint %2."
		).arg(
			_state.rawId
		).arg(_state.keyFingerprint));

	co_await announceLayerIfNeeded();
	_owner->scheduleDeferredInboundReplay(id());
	co_return true;
}

Task<bool> Chat::announceLayerIfNeeded() {
	if (_state.state != State::Ready
		|| _state.myLayer >= SecretApi::details::kCurrentLayer) {
		co_return false;
	}
	const auto announce = [&]() -> Task<bool> {
		_state.myLayer = SecretApi::details::kCurrentLayer;
		co_return co_await sendNotifyLayer();
	};
	auto retryable = false;
	if (co_await commitProtocolState(announce, &retryable)) {
		co_return true;
	}
	if (retryable) {
		_owner->scheduleChatStorageRetry(id());
	} else {
		LOG(("SecretChats Error: layer write failed for %1.").arg(rawId()));
	}
	co_return false;
}

Task<bool> Chat::sendNotifyLayer() {
	co_return co_await sendServiceAction(
		SecretApi::MTP_decryptedMessageActionNotifyLayer(
			MTP_int(SecretApi::details::kCurrentLayer)));
}

Task<bool> Chat::sendText(TextWithEntities text, MsgId replyTo) {
	Expects(_state.state == State::Ready);

	constexpr auto kPartLimit = 4096;
	const auto send = [&]() -> Task<bool> {
		auto sent = false;
		auto part = tr::marked();
		while (TextUtilities::CutPart(part, text, kPartLimit)) {
			TextUtilities::Trim(part);
			if (part.empty()) {
				continue;
			} else if (!co_await sendTextPart(part, base::take(replyTo))) {
				co_return false;
			}
			sent = true;
		}
		co_return sent;
	};
	co_return co_await commitProtocolState(send);
}

Task<bool> Chat::sendTextPart(const TextWithEntities &text, MsgId replyTo) {
	const auto randomId = allocateRandomId();
	const auto msgId = ++_state.lastMsgId;
	const auto replyToRandomId = co_await replyRandomIdFor(replyTo);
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
	auto wrapper = BuildWrapper(_state, message);
	if (!co_await enqueueAndSend(
		{
			.seq = seq,
			.randomId = randomId,
			.msgId = msgId,
			.wrapper = std::move(wrapper),
		},
		&record,
		[=](HistoryRecord &stored) { showTextMessage(stored); })) {
		--_state.lastMsgId;
		co_return false;
	}
	co_return true;
}

Task<> Chat::sendSticker(
		not_null<DocumentData*> document,
		const SecretApi::MTPDecryptedMessageMedia &media,
		MsgId replyTo) {
	if (_state.state == State::Ready) {
		co_await commitProtocolState([&] {
			return enqueueSticker(document, media, replyTo);
		});
	}
}

Task<bool> Chat::enqueueSticker(
		not_null<DocumentData*> document,
		const SecretApi::MTPDecryptedMessageMedia &media,
		MsgId replyTo) {
	Expects(_state.state == State::Ready);

	const auto randomId = allocateRandomId();
	const auto msgId = ++_state.lastMsgId;
	const auto date = base::unixtime::now();
	const auto replyToRandomId = co_await replyRandomIdFor(replyTo);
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
	auto wrapper = BuildWrapper(_state, message);
	co_return co_await enqueueAndSend(
		{
			.seq = seq,
			.randomId = randomId,
			.msgId = msgId,
			.wrapper = std::move(wrapper),
		},
		&record,
		[=](HistoryRecord &stored) {
		addLocalFileItem(
			stored,
			tr::marked(),
			MaterializedMedia{ .document = document });
		if (arrivalWindowed()) {
			registerArrivedIndex(int(_history.size()) - 1);
		}
	});
}

Task<bool> Chat::sendServiceAction(
		const SecretApi::MTPDecryptedMessageAction &action,
		HistoryRecord *record,
		Fn<Task<bool>()> storeChanges) {
	const auto send = [&] {
		return enqueueServiceAction(action, record, std::move(storeChanges));
	};
	co_return _protocol.active()
		? co_await send()
		: co_await commitProtocolState(send);
}

Task<bool> Chat::enqueueServiceAction(
		const SecretApi::MTPDecryptedMessageAction &action,
		HistoryRecord *record,
		Fn<Task<bool>()> storeChanges) {
	if (_state.state != State::Ready) {
		LOG(("SecretChats Error: "
			"service action %1 refused in chat %2, state %3."
			).arg(
				int(action.type()))
			.arg(_state.rawId)
			.arg(int(_state.state)));
		if (record) {
			WipeRecord(*record);
		}
		co_return false;
	}
	const auto randomId = allocateRandomId();
	if (record) {
		record->randomId = randomId;
	}
	const auto message = SecretApi::MTP_decryptedMessageService(
		MTP_long(randomId),
		action);
	const auto seq = _state.outSeqNo;
	auto wrapper = BuildWrapper(_state, message);
	co_return co_await enqueueAndSend(
		{
			.seq = seq,
			.randomId = randomId,
			.service = true,
			.wrapper = std::move(wrapper),
		},
		record,
		[=](HistoryRecord &stored) { showServiceRecord(stored); },
		std::move(storeChanges));
}

Task<> Chat::setTTL(int32 ttl) {
	const auto change = Ttl::Change(ttl);
	if (_state.state != State::Ready || !change || _state.ttl == *change) {
		co_return;
	}
	co_await commitProtocolState([&]() -> Task<bool> {
		_state.ttl = *change;
		auto record = HistoryRecord{
			.msgId = ++_state.lastMsgId,
			.out = true,
			.ttlChange = true,
			.ttl = *change,
			.date = base::unixtime::now(),
		};
		co_return co_await sendServiceAction(
			SecretApi::MTP_decryptedMessageActionSetMessageTTL(
				MTP_int(*change)),
			&record);
	});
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

Task<bool> Chat::flushHistory(bool revoke) {
	co_return co_await clearHistory([&](Fn<Task<bool>()> clear)
		-> Task<bool> {
		co_return revoke && _state.state == State::Ready
			? co_await sendServiceAction(
				SecretApi::MTP_decryptedMessageActionFlushHistory(),
				nullptr,
				std::move(clear))
			: co_await session().local().secretChatTransaction(clear);
	});
}

void Chat::historyCleared() {
	cancelPendingUploads();
	_scrubScheduled = false;
	_pendingScrub.clear();
	_scrubbingIds.clear();
	invalidateViews();
	_previewDeadlines.clear();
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

Task<bool> Chat::enqueueAndSend(
		OutboxOp &&op,
		HistoryRecord *record,
		Fn<void(HistoryRecord&)> show,
		Fn<Task<bool>()> storeChanges) {
	Expects(_protocol.active());
	Outbox::Enqueue(_state, std::move(op));
	const auto committed = co_await session().local().secretChatTransaction(
		[&]()
		-> Task<bool> {
		co_return (!storeChanges || co_await storeChanges())
			&& (!record || co_await logAppend(*record))
			&& co_await outboxLogAppend(_state.outbox.back());
	});
	if (!committed) {
		if (record) {
			WipeRecord(*record);
		}
		Outbox::Rollback(_state);
		co_return false;
	}
	const auto randomId = _state.outbox.back().randomId;
	if (record) {
		afterProtocolCommit([=, stored = std::move(*record)]() mutable {
			if (!stored.ttlChange && !stored.screenshot) {
				rememberItem(stored.randomId, stored.msgId);
			}
			_history.push_back(std::move(stored));
			show(_history.back());
		});
	}
	afterProtocolCommit([=] {
		if (const auto pending = opByRandomId(randomId); pending
			&& _state.state == State::Ready) {
			sendOp(*pending);
		}
	});
	_protocol.defer([this, next = _state.outSeqNo]() -> Task<> {
		if (_state.outSeqNo == next) {
			co_await maybeRekey();
		}
	});
	co_return true;
}

void Chat::sendOp(const OutboxOp &op) {
	if (!op.service && _pendingSendFailures.contains(op.randomId)) {
		return;
	}
	Expects(!op.storedCiphertext);
	sendOpWithWrapper(op, op.wrapper);
}

void Chat::sendOpWithWrapper(const OutboxOp &op, const QByteArray &wrapper) {
	Expects(_state.state == State::Ready);
	Expects(_state.key.size() == kKeySize);

	const auto randomId = op.randomId;
	const auto done = [=](
			const MTPmessages_SentEncryptedMessage &result,
			mtpRequestId requestId) {
		if (!post([=]() -> Task<> {
			if (!finishRequest(randomId, requestId)) {
				co_return;
			}
			co_await result.match([&](
					const MTPDmessages_sentEncryptedFile &data) {
				return applySentFile(randomId, data.vdate().v, data.vfile());
			}, [&](const MTPDmessages_sentEncryptedMessage &data) {
				return applySent(randomId, data.vdate().v);
			});
		})) {
			_retryResume |= finishRequest(randomId, requestId);
		}
	};
	const auto fail = [=](const MTP::Error &error, mtpRequestId requestId) {
		if (!post([=]() -> Task<> {
			if (finishRequest(randomId, requestId)) {
				co_await failSent(randomId, error);
			}
		})) {
			_retryResume |= finishRequest(randomId, requestId);
		}
	};

	const auto history = this->history();
	if (op.file.kind != OutboxFileKind::None) {
		history->sendRequestId = _api.request(
			MTPmessages_SendEncryptedFile(
				MTP_flags(0),
				inputChat(),
				MTP_long(randomId),
				MTP_bytes(wrapper),
				InputEncryptedFile(op.file))
		).done(done).fail(fail).afterRequest(
			history->sendRequestId
		).send();
	} else {
		history->sendRequestId = op.service
			? _api.request(
				MTPmessages_SendEncryptedService(
					inputChat(),
					MTP_long(randomId),
					MTP_bytes(wrapper)
				)).done(done).fail(fail).afterRequest(
				history->sendRequestId
			).send()
			: _api.request(MTPmessages_SendEncrypted(
				MTP_flags(MTPmessages_SendEncrypted::Flag(0)),
				inputChat(),
				MTP_long(randomId),
				MTP_bytes(wrapper)
			)).done(done).fail(fail).afterRequest(
				history->sendRequestId
			).send();
	}
	_sendRequests[randomId].emplace(history->sendRequestId);
}

Task<> Chat::applySent(uint64 randomId, TimeId date) {
	co_await finishSent(randomId, std::nullopt);
}

Task<> Chat::failUploadedFile(int64 msgId) {
	if (_pendingUploads.contains(msgId)) {
		forgetPendingUpload(msgId);
		co_await dropSendingMedia(msgId);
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

Task<> Chat::failSent(uint64 randomId, const MTP::Error &error) {
	LOG(("SecretChats Error: send %1 in chat %2 failed: %3."
		).arg(
			randomId
		).arg(
			_state.rawId
		).arg(error.type()));
	const auto op = opByRandomId(randomId);
	if (!op) {
		co_return;
	}
	switch (Outbox::OnFailure(_sendRetries, randomId, error.type())) {
	case Outbox::Failure::Close:
		co_await _owner->applyClosedRpcError(this);
		co_return;
	case Outbox::Failure::Retry:
		co_await sendStoredOp(randomId);
		co_return;
	case Outbox::Failure::Fail:
		co_await failOutgoing(randomId);
		co_return;
	}
}

OutboxOp *Chat::opByRandomId(uint64 randomId) {
	return Outbox::Find(_state, randomId);
}

Task<bool> Chat::wipeOutbox() {
	if (!_state.outbox.empty() && !co_await outboxLogClear()) {
		co_return false;
	}
	forgetOutbox();
	co_return true;
}

void Chat::forgetOutbox() {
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
	forgetOutbox();
	for (auto &record : _history) {
		scrubRecordMedia(record);
		WipeRecord(record);
	}
	_history.clear();
	invalidateSearchCache();
}

Task<InboundAdmission> Chat::handleEncrypted(
		const QByteArray &data,
		TimeId date,
		const EnvelopeFile &file,
		std::optional<int32> liveQts) {
	co_return co_await inbound().receive(data, date, file, liveQts);
}

Inbound Chat::inbound() {
	return Inbound(
		_state,
		{
			.adoptKey = [this]() -> Task<bool> {
				co_return co_await commitProtocolState([&]() -> Task<bool> {
					adoptRekeyKey();
					co_await maybeSendNoop();
					co_return true;
				});
			},
			.notifyLayer = [this]() -> Task<> {
				if (!_unparsableLayerNotified) {
					_unparsableLayerNotified = co_await sendNotifyLayer();
				}
			},
			.syncPeer = [this] { syncPeer(); },
			.discard = [this](const QString &reason)
				-> Task<InboundAdmission> {
				co_return co_await failAndDiscard(reason);
			},
			.earlyResend = [this](const auto &message, const auto &data)
				-> Task<bool> {
				const auto randomId = uint64(data.vrandom_id().v);
				if (!co_await applyInboundAction(
						message,
					randomId,
					data.vaction())) {
					co_return false;
				}
				rememberRandomId(randomId);
				co_return true;
			},
			.requestResend = [this](Resend::Range range) -> Task<bool> {
				co_return co_await requestResend(range);
			},
			.persist = [this](ChatState &state) {
				return _owner->saveState(state);
			},
			.apply = [this](const auto &message) -> Task<bool> {
				co_return co_await applyInbound(message);
			},
			.maybeRekey = [this]() -> Task<> { co_await maybeRekey(); },
		});
}

Task<> Chat::injectViaBotForTest(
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
	co_await applyInbound({
		.object = QByteArray(
			reinterpret_cast<const char*>(serialized.constData()),
			serialized.size() * sizeof(mtpPrime)),
		.date = base::unixtime::now(),
		.seq = -1,
	});
}

Task<bool> Chat::applyInbound(const PendingInbound &message) {
	const auto parsed = Inbound::Parse(message);
	if (!parsed) {
		LOG(("SecretChats Error: could not parse content in chat %1."
			).arg(_state.rawId));
		co_return co_await commitInbound(message, nullptr);
	}
	_unparsableLayerNotified = false;
	auto applied = true;
	co_await parsed->match([&](const SecretApi::MTPDdecryptedMessage &data)
		-> Task<> {
		applied = co_await applyInboundMessage(
			message,
			data.vrandom_id().v,
			data.vttl().v,
			qs(data.vmessage()),
			data.ventities().value_or_empty(),
			ReadViaBotName(data.vvia_bot_name().value_or_empty()),
			data.vmedia(),
			data.vgrouped_id().value_or_empty(),
			data.vreply_to_random_id().value_or_empty());
	}, [&](const SecretApi::MTPDdecryptedMessage46 &data) -> Task<> {
		applied = co_await applyInboundMessage(
			message,
			data.vrandom_id().v,
			data.vttl().v,
			qs(data.vmessage()),
			data.ventities().value_or_empty(),
			ReadViaBotName(data.vvia_bot_name().value_or_empty()),
			data.vmedia(),
			0,
			data.vreply_to_random_id().value_or_empty());
	}, [&](const SecretApi::MTPDdecryptedMessage23 &data) -> Task<> {
		applied = co_await applyInboundMessage(
			message,
			data.vrandom_id().v,
			data.vttl().v,
			qs(data.vmessage()),
			{},
			QString(),
			&data.vmedia(),
			0,
			0);
	}, [&](const SecretApi::MTPDdecryptedMessage8 &data) -> Task<> {
		applied = co_await applyInboundMessage(
			message,
			data.vrandom_id().v,
			0,
			qs(data.vmessage()),
			{},
			QString(),
			&data.vmedia(),
			0,
			0);
	}, [&](const SecretApi::MTPDdecryptedMessageService &data) -> Task<> {
		applied = co_await commitInboundAction(
			message,
			data.vrandom_id().v,
			data.vaction());
	}, [&](const SecretApi::MTPDdecryptedMessageService8 &data) -> Task<> {
		applied = co_await commitInboundAction(
			message,
			data.vrandom_id().v,
			data.vaction());
	});
	co_return applied;
}

Task<bool> Chat::applyInboundMessage(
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
		co_return co_await commitInbound(message, nullptr);
	}
	const auto duplicate = co_await hasSeenRandomId(randomId);
	if (!duplicate) {
		co_return false;
	} else if (*duplicate) {
		co_return co_await commitInbound(message, nullptr);
	}
	auto record = HistoryRecord{
		.msgId = _state.lastMsgId + 1,
		.randomId = randomId,
		.unread = true,
		.ttl = Ttl::ForMessage(ttl),
		.date = message.date,
		.text = text,
		.entitiesTl = SerializeEntities(entities),
		.mediaTl = textOnly ? QByteArray() : SerializeMedia(*media),
		.file = textOnly ? EnvelopeFile() : message.file,
		.groupedId = textOnly ? 0 : groupedId,
		.replyToRandomId = replyToRandomId,
		.viaBotName = viaBotName,
	};
	co_return co_await commitInbound(message, &record);
}

Task<bool> Chat::commitInboundAction(
		const PendingInbound &message,
		uint64 randomId,
		const SecretApi::MTPDecryptedMessageAction &action) {
	const auto duplicate = co_await hasSeenRandomId(randomId);
	if (!duplicate) {
		co_return false;
	} else if (*duplicate) {
		co_return co_await commitInbound(message, nullptr);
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
		const auto change = Ttl::Change(ttl);
		if (!change) {
			co_return co_await commitInbound(message, nullptr);
		}
		auto record = HistoryRecord{
			.msgId = _state.lastMsgId + 1,
			.randomId = randomId,
			.ttlChange = ttlChange,
			.screenshot = screenshot,
			.ttl = *change,
			.date = message.date,
		};
		co_return co_await commitInbound(message, &record);
	}
	if (action.type()
		== SecretApi::mtpc_decryptedMessageActionReadMessages) {
		co_return co_await commitContentRead(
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
		const auto applyAction = [&]() -> Task<bool> {
			co_await action.match(
				[&](const RequestKeyAction &data) -> Task<> {
					co_await applyRekeyRequest(
						data.vexchange_id().v,
						qba(data.vg_a()));
				},
				[&](const AcceptKeyAction &data) -> Task<> {
					const auto key
						= data.vkey_fingerprint().v;
					co_await applyRekeyAccept(
						data.vexchange_id().v,
						qba(data.vg_b()),
						uint64(key));
				},
				[&](const CommitKeyAction &data) -> Task<> {
					const auto key
						= data.vkey_fingerprint().v;
					co_await applyRekeyCommit(
						data.vexchange_id().v,
						uint64(key));
				},
				[&](const AbortKeyAction &data) -> Task<> {
					const auto id = data.vexchange_id().v;
					co_await applyRekeyAbort(id);
				},
				[&](const auto &) -> Task<> {
					Unexpected("Rekey action type.");
				co_return; });
			co_return co_await commitInbound(message, nullptr);
		};
		if (!co_await commitProtocolState(applyAction)) {
			co_return false;
		}
		rememberRandomId(randomId);
		co_return true;
	}
	}
	if (action.type()
		== SecretApi::mtpc_decryptedMessageActionFlushHistory) {
		if (!co_await clearHistory([&](Fn<Task<bool>()> clear) -> Task<bool> {
			co_return co_await commitInbound(
				message,
				nullptr,
				std::move(clear));
		})) {
			co_return false;
		}
		rememberRandomId(randomId);
		co_return true;
	}
	if (action.type() == SecretApi::mtpc_decryptedMessageActionNotifyLayer) {
		auto updated = message;
		updated.layer = std::max(
			message.layer,
			action.c_decryptedMessageActionNotifyLayer().vlayer().v);
		if (!co_await commitInbound(updated, nullptr)) {
			co_return false;
		}
	} else if (!co_await applyInboundAction(message, randomId, action)
		|| !co_await commitInbound(message, nullptr)) {
		co_return false;
	}
	rememberRandomId(randomId);
	co_return true;
}

Task<bool> Chat::commitInbound(
		const PendingInbound &message,
		HistoryRecord *record,
		Fn<Task<bool>()> storeChanges) {
	auto state = _state;
	const auto wipe = gsl::finally([&] { WipeState(state); });
	if (record) {
		state.lastMsgId = record->msgId;
		if (record->ttlChange) {
			state.ttl = record->ttl;
		}
	}
	const auto acknowledged = Inbound::Advance(state, message);
	const auto committed = co_await session().local().commitSecretChatInbound(
		message.liveQts,
		[&]() -> Task<bool> {
		if (storeChanges && !co_await storeChanges()) {
			co_return false;
		}
		for (const auto randomId : acknowledged) {
			if (!co_await outboxLogRemove(randomId)) {
				co_return false;
			}
		}
		co_return (!record || co_await logAppend(*record))
			&& co_await _owner->saveState(state);
	});
	if (!committed) {
		if (record) {
			WipeRecord(*record);
		}
		co_return false;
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
	co_return true;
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

Task<uint64> Chat::replyRandomIdFor(MsgId replyTo) const {
	if (!replyTo) {
		co_return 0;
	}
	if (const auto cached = cachedHead(replyTo.bare)) {
		co_return cached->randomId;
	}
	const auto record = co_await readHead(replyTo.bare);
	co_return record ? record->randomId : 0;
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
	if (!record.payloadLoaded
		|| hidden(record.msgId)) {
		return nullptr;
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
		.mediaSpoiler = Ttl::Covered(record),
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

Task<> Chat::scheduleTtlCheck() {
	const auto started = crl::now();
	const auto now = base::unixtime::now();
	auto &local = session().local();
	const auto delay = co_await _ttlScheduler.nextCheck(
		now,
		_history,
		[&](TimeId after) -> Task<std::optional<TimeId>> {
			co_return co_await local.nextSecretChatDeadline(id(), after);
		},
		[&]() -> Task<bool> {
			const auto expired = co_await local.expiredSecretChatMessageIds(
				id(),
				now,
				1,
				TimeId(0),
				int64(0));
			co_return expired && expired->empty();
		});
	if (delay) {
		const auto elapsed = crl::now() - started;
		_ttlTimer.callOnce(std::max(*delay - elapsed, crl::time(0)));
	} else {
		_ttlTimer.cancel();
	}
}

Task<> Chat::applyHistoryCounts() {
	const auto history = this->history();
	if (_state.inboxReadTillId == INT64_MAX) {
		history->setUnreadCount(0);
	} else {
		const auto unread = co_await session().local().countSecretChatHeads(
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

Task<bool> Chat::logAppend(HistoryRecord &record) {
	co_return co_await writeRecord(record, false);
}

Task<> Chat::logUpdate(const HistoryRecord &record) {
	co_await writeHead(record);
}

Task<bool> Chat::outboxLogAppend(const OutboxOp &op) {
	co_return co_await _owner->logOutbox(
		id(),
		{
			.type = Storage::details::SecretChatLogOp::Type::
				Append,
			.key = qint64(op.randomId),
			.payload = SerializeOutboxOp(op),
		});
}

Task<bool> Chat::outboxLogUpdate(const OutboxOp &op) {
	co_return co_await _owner->logOutbox(
		id(),
		{
			.type = Storage::details::SecretChatLogOp::Type::
				Update,
			.key = qint64(op.randomId),
			.payload = SerializeOutboxOp(op),
		});
}

Task<bool> Chat::outboxLogRemove(uint64 randomId) {
	co_return co_await _owner->logOutbox(
		id(),
		{
			.type = Storage::details::SecretChatLogOp::Type::
				Remove,
			.key = qint64(randomId),
		});
}

Task<bool> Chat::outboxLogClear() {
	co_return co_await _owner->logOutbox(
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

Task<std::optional<bool>> Chat::hasSeenRandomId(uint64 randomId) const {
	if (_seenRandomIds.contains(randomId)
		|| _olderSeenRandomIds.contains(randomId)) {
		co_return true;
	}
	const auto count = co_await session().local().countSecretChatHeads(
		id(),
		{ .filter = HeadFilter::RandomId, .randomId = randomId });
	co_return count ? std::make_optional(*count > 0) : std::nullopt;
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

Task<bool> Chat::applyInboundAction(
		const PendingInbound &message,
		uint64 randomId,
		const SecretApi::MTPDecryptedMessageAction &action) {
	if (action.type()
		== SecretApi::mtpc_decryptedMessageActionDeleteMessages) {
		if (!randomId) {
			LOG(("SecretChats Info: malformed delete random_id in chat %1."
				).arg(_state.rawId));
			co_return true;
		}
		co_return co_await Deletion::ApplyPeer(
			randomId,
			message.seq,
			[&]() -> Task<std::optional<bool>> {
				co_return co_await hasSeenRandomId(randomId);
			},
			[&](Storage::details::InboundDeletionWitness witness)
				-> Task<Storage::DeletionResult> {
				const auto &data = action
					.c_decryptedMessageActionDeleteMessages();
				co_return co_await applyDeleteMessages(
					data.vrandom_ids().v,
					witness);
			},
			[&] { rememberRandomId(randomId); });
	}
	if (_seenRandomIds.contains(randomId)
		|| _olderSeenRandomIds.contains(randomId)) {
		LOG(("SecretChats Info: duplicate random_id in chat %1."
			).arg(_state.rawId));
		co_return true;
	}
	if (action.type() == SecretApi::mtpc_decryptedMessageActionResend) {
		const auto &data = action.c_decryptedMessageActionResend();
		co_return co_await serveResend(
			data.vstart_seq_no().v,
			data.vend_seq_no().v);
	}
	if (action.type() != SecretApi::mtpc_decryptedMessageActionNoop) {
		LOG(("SecretChats Info: unhandled action %1 in chat %2."
			).arg(
				int(action.type())
			).arg(_state.rawId));
	}
	co_return true;
}

Task<> Chat::readHistory(TimeId observed) {
	if (!observed) {
		observed = base::unixtime::now();
	}
	const auto heads = co_await queryHeads({
		.filter = HeadFilter::Inbound,
		.limit = 1,
		.newestFirst = true,
	});
	if (heads && !heads->empty()) {
		const auto &record = heads->front();
		co_await readUpToDate(record.date, MsgId(record.msgId), observed);
	}
}

Task<> Chat::readHistoryTill(TimeId date, MsgId till, TimeId observed) {
	co_await readUpToDate(date, till, observed);
}

void Chat::scrubRecordMedia(const HistoryRecord &record) {
	auto &data = session().data();
	const auto cache = data.secretChatCache(id(), false);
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
		? data.secretDocumentIfExists(localId)
		: nullptr;
	const auto envelopePhoto = record.file.valid()
		? data.secretPhotoIfExists(localId)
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
		cache->remove(Data::DocumentThumbCacheKey(record.file.dcId, localId));
		if (const auto key = location.cacheKey()) {
			cache->remove(key);
		}
	}
	for (const auto document : { liveDocument, envelopeDocument }) {
		if (document) {
			if (const auto player = Media::Player::maybeInstance()) {
				player->stopForDocument(document);
			}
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
	const auto record = cachedHead(msgId.bare);
	return !record
		|| !recordAccessible(msgId)
		|| !record->payloadLoaded
		|| Ttl::Covered(*record);
}

int32 Chat::mediaTtl(MsgId msgId) const {
	const auto cached = cachedHead(msgId.bare);
	return cached ? cached->ttl : 0;
}

bool Chat::mediaOpenAllowed(MsgId msgId) const {
	const auto record = cachedHead(msgId.bare);
	return record
		&& recordAccessible(msgId)
		&& Ttl::OnOpen(*record, [] {}) == Ttl::Open::Allow;
}

Task<bool> Chat::openTimedMedia(MsgId msgId) {
	const auto index = co_await ensureHead(msgId.bare);
	if (index < 0 || !recordAccessible(msgId)) {
		co_return false;
	}
	const auto i = &_history[index];
	if (!i->payloadLoaded) {
		co_await ensurePayloadAt(index);
		if (!recordAccessible(msgId)) {
			co_return false;
		}
	}
	switch (Ttl::OnOpen(*i, [] {})) {
	case Ttl::Open::Allow: co_return true;
	case Ttl::Open::Deny: co_return false;
	case Ttl::Open::Start: break;
	}
	const auto deadline = Ttl::Deadline(*i, base::unixtime::now());
	const auto write = [&]() -> Task<bool> {
		auto head = *i;
		head.destroyAt = deadline;
		co_return co_await writeHead(head);
	};
	const auto saved = (_state.state == State::Ready)
		? co_await sendServiceAction(
			SecretApi::MTP_decryptedMessageActionReadMessages(
			MTP_vector<MTPlong>(
				QVector<MTPlong>{ MTP_long(
				i->randomId) })),
				nullptr,
			write)
		: co_await session().local().secretChatTransaction(write);
	if (!saved) {
		co_return false;
	}
	startDestroyCountdown(*i, deadline);
	co_await scheduleTtlCheck();
	co_return !ExpiredAt(deadline, base::unixtime::now());
}

Task<bool> Chat::writeDeadlines(
		const base::flat_map<int64, TimeId> &deadlines) {
	for (const auto &[id, deadline] : deadlines) {
		const auto cached = cachedHead(id);
		auto head = cached
			? std::make_optional(*cached)
			: co_await readHead(id);
		if (!head) {
			co_return false;
		}
		const auto wipe = gsl::finally([&] { WipeRecord(*head); });
		head->destroyAt = deadline;
		if (!co_await writeHead(*head)) {
			co_return false;
		}
	}
	co_return true;
}

Task<> Chat::publishDeadlines(
	const base::flat_map<int64, TimeId> &deadlines) {
	_owner->applyFileDeadlines(id(), deadlines);
	for (const auto &[id, deadline] : deadlines) {
		const auto index = recordIndexByMsgId(MsgId(id));
		if (index < int(
			_history.size())
			&& _history[index].msgId == id) {
			startDestroyCountdown(_history[index], deadline);
		}
	}
	if (!deadlines.empty()) {
		co_await scheduleTtlCheck();
	}
}

Task<bool> Chat::commitContentRead(
		const PendingInbound &message,
		uint64 randomId,
		const QVector<MTPlong> &randomIds) {
	const auto now = base::unixtime::now();
	auto deadlines = base::flat_map<int64, TimeId>();
	const auto wanted = Deletion::UniqueRandomIds(randomIds);
	auto left = std::span<const uint64>(wanted);
	while (!left.empty()) {
		const auto batch = left.first(
			std::min(
				left.size(),
				size_t(Deletion::kRandomIdBatch)));
		left = left.subspan(batch.size());
		auto matched = base::flat_set<uint64>();
		auto last = std::numeric_limits<int64>::max();
		while (matched.size() < batch.size()) {
			const auto records = co_await queryHeads({
				.filter = HeadFilter::RandomId,
				.last = last,
				.randomIds = batch,
				.limit = Ttl::kContentReadPage,
				.newestFirst = true,
			});
			if (!records) {
				co_return false;
			}
			for (const auto &record : *records) {
				const auto id = record.randomId;
				if (!ranges::binary_search(batch, id)
					|| !Ttl::ContentReadTarget(record, id)
					|| !matched.emplace(id).second) {
					continue;
				}
				if (Ttl::CanStart(record)
					&& OutboxSendStatus(_state, record) == MessageFlag()) {
					const auto deadline = Ttl::Deadline(record, now);
					deadlines.emplace(record.msgId, deadline);
					(void)cacheHead(record);
				}
			}
			if (records->size() < Ttl::kContentReadPage) {
				break;
			}
			last = records->back().msgId - 1;
		}
	}
	if (!co_await commitInbound(
		message,
		nullptr,
		[&]() -> Task<bool> {
			co_return co_await writeDeadlines(deadlines);
		})) {
		co_return false;
	}
	rememberRandomId(randomId);
	co_await publishDeadlines(deadlines);
	co_return true;
}

Task<> Chat::readUpToDate(TimeId maxDate, MsgId tillId, TimeId observed) {
	const auto now = observed ? observed : base::unixtime::now();
	auto till = tillId ? tillId.bare : int64(0);
	if (!till) {
		const auto heads = co_await queryHeads({
			.filter = HeadFilter::Inbox,
			.maxDate = maxDate,
			.limit = 1,
			.newestFirst = true,
		});
		if (!heads) {
			co_return;
		}
		if (!heads->empty()) {
			till = heads->front().msgId;
		}
	}
	const auto newTill = std::max(_state.inboxReadTillId, till);
	if (newTill > _state.inboxReadTillId) {
		auto deadlines = base::flat_map<int64, TimeId>();
		auto complete = true;
		auto first = int64(1);
		while (true) {
			auto heads = co_await queryHeads({
				.filter = HeadFilter::InboxTtl,
				.first = first,
				.last = newTill,
				.limit = Ttl::kReadPage,
			});
			if (!heads) {
				co_return;
			} else if (heads->empty()) {
				break;
			}
			const auto pageLast = heads->back().msgId;
			complete = co_await collectReadDeadlines(
				*heads,
				now,
				false,
				deadlines);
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
			|| !co_await session().local().secretChatTransaction(
				[&]() -> Task<bool> {
			co_return co_await writeDeadlines(deadlines)
				&& co_await _owner->saveState(state);
		})) {
			co_return;
		}
		std::swap(_state, state);
		updateUnreadFlags();
		co_await publishDeadlines(deadlines);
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
		co_await applyHistoryCounts();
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

Task<> Chat::applyMessagesRead(TimeId maxDate, TimeId readAt) {
	const auto latest = co_await queryHeads({
		.filter = HeadFilter::Outbound,
		.maxDate = maxDate,
		.limit = 1,
		.newestFirst = true,
	});
	const auto readTillId = (latest && !latest->empty())
		? latest->front().msgId : int64(0);
	auto deadlines = base::flat_map<int64, TimeId>();
	auto complete = latest.has_value();
	auto first = int64(1);
	while (complete) {
		auto candidates = co_await queryHeads({
			.filter = HeadFilter::OutboxTtl,
			.first = first,
			.maxDate = maxDate,
			.limit = Ttl::kReadPage,
		});
		if (!candidates) {
			complete = false;
			break;
		} else if (candidates->empty()) {
			break;
		}
		const auto pageLast = candidates->back().msgId;
		complete = co_await collectReadDeadlines(
			*candidates,
			readAt,
			true,
			deadlines);
		if (!complete) {
			break;
		}
		first = pageLast + 1;
	}
	const auto advanced = (readTillId > _state.outboxReadTillId);
	if (complete && !advanced && deadlines.empty()) {
		co_return;
	}
	auto state = _state;
	const auto wipe = gsl::finally([&] { WipeState(state); });
	state.outboxReadTillId = std::max(state.outboxReadTillId, readTillId);
	if (!complete
		|| !co_await session().local().secretChatTransaction([&]()
			-> Task<bool> {
		co_return co_await writeDeadlines(deadlines)
			&& co_await _owner->saveState(state);
	})) {
		if (Ttl::DeferReceipt(_pendingReadReceipts, maxDate, readAt)) {
			base::call_delayed(
				1000,
				[weak = base::make_weak(this)] {
				if (weak) {
					const auto receipts = base::take(
						weak->_pendingReadReceipts);
					for (const auto &[date, observed] :
						receipts) {
						weak->post([=] {
							return weak->applyMessagesRead(date, observed);
						});
					}
				}
			});
		}
		co_return;
	}
	std::swap(_state, state);
	co_await publishDeadlines(deadlines);
	if (advanced) {
		if (const auto history = session().data().historyLoaded(
			_peer)) {
			history->outboxRead(MsgId(readTillId));
		}
	}
}

Task<bool> Chat::requestResend(Resend::Range range) {
	const auto wire = Resend::ToWire(_state, range);
	LOG(("SecretChats Info: requesting resend %1..%2 in chat %3."
		).arg(
			range.first)
		.arg(range.last)
		.arg(_state.rawId));
	co_return co_await commitProtocolState([&]() -> Task<bool> {
		_state.resendRequestedTill = range.last;
		co_return co_await sendServiceAction(
			SecretApi::MTP_decryptedMessageActionResend(
				MTP_int(wire.first),
				MTP_int(wire.last)));
	});
}

Task<bool> Chat::serveResend(int32 startWire, int32 endWire) {
	const auto [status, range] = _resends.check(
		_state,
		{ startWire, endWire },
		crl::now());
	switch (status) {
	case Resend::Status::BadBounds:
		co_return co_await failAndDiscard(u"Bad resend request bounds."_q)
			== InboundAdmission::Accepted;
	case Resend::Status::TooLarge:
		co_return co_await failAndDiscard(u"Too large resend request."_q)
			== InboundAdmission::Accepted;
	case Resend::Status::Throttled:
		LOG(("SecretChats Error: throttling resend flood in chat %1."
			).arg(_state.rawId));
		co_return true;
	case Resend::Status::Serve:
		break;
	}
	LOG(("SecretChats Info: serving resend %1..%2 in chat %3."
		).arg(
			range.first)
		.arg(range.last)
		.arg(_state.rawId));
	co_return co_await serveResendRange(range.first, range.last, 1);
}

Task<bool> Chat::applyDiscarded(bool deleteHistory, bool notifyServer) {
	if (mergePendingDiscard(deleteHistory, notifyServer)) {
		co_return false;
	}
	auto retryable = false;
	if (co_await closeChat(notifyServer, deleteHistory, &retryable)) {
		co_return true;
	} else if (retryable) {
		_pendingDiscard = PendingDiscard{ deleteHistory, notifyServer };
		_owner->scheduleChatStorageRetry(id());
	} else {
		LOG(("SecretChats Error: could not persist discard for chat %1."
			).arg(rawId()));
	}
	co_return false;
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
		weak->post([=]() -> Task<> {
			weak->_state.discardPending = false;
			if (!co_await weak->persist()) {
				weak->_state.discardPending = true;
			}
		});
	}).fail([weak = base::make_weak(this)](const MTP::Error &error) {
		if (!weak) {
			return;
		}
		LOG(("SecretChats Error: discardEncryption for %1 failed: %2."
			).arg(
				weak->_state.rawId)
			.arg(error.type()));
		weak->post([=]() -> Task<> {
			weak->_state.discardPending = false;
			if (!co_await weak->persist()) {
				weak->_state.discardPending = true;
			}
		});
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
			weak->post([=] {
				return weak->_owner->applyClosedRpcError(weak.get());
			});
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

Task<bool> Chat::persist() {
	co_return co_await _owner->saveState(_state);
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
