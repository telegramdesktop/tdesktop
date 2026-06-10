/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "secret_chats/secret_chats_chat.h"

#include "apiwrap.h"
#include "base/random.h"
#include "base/unixtime.h"
#include "data/data_secret_chat.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "history/history.h"
#include "history/history_item.h"
#include "history/history_item_helpers.h"
#include "main/main_session.h"
#include "mtproto/mtproto_dh_utils.h"
#include "secret_chats/secret_chats_encryption.h"
#include "secret_chats/secret_chats_instance.h"
#include "secret_scheme.h"

namespace SecretChats {
namespace {

constexpr auto kWrapperRandomBytes = 15;

[[nodiscard]] QByteArray BuildWrapper(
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

} // namespace

Chat::Chat(not_null<Instance*> owner, ChatState &&state)
: _owner(owner)
, _state(std::move(state)) {
	const auto data = &session().data();
	const auto user = data->user(_state.userId);
	if (!user->isMinimalLoaded()) {
		LOG(("SecretChats Info: user %1 of chat %2 is not loaded yet."
			).arg(
				_state.userId.bare
			).arg(_state.rawId));
	}
	_peer = data->secretChat(_state.id());
	_peer->setUser(user);
	syncPeer();
	materializeHistory();
}

Chat::~Chat() {
	if (_requestId) {
		session().api().request(_requestId).cancel();
	}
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
		checkStillExists();
		resendUnsent();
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

	_requestId = session().api().request(
		MTPmessages_RequestEncryption(
			user()->inputUser(),
			MTP_int(_state.rawId),
			MTP_bytes(_state.gaOrB)
		)).done([=](const MTPEncryptedChat &result) {
		_requestId = 0;
		apply(result);
	}).fail([=](const MTP::Error &error) {
		_requestId = 0;
		LOG(("SecretChats Error: requestEncryption for %1 failed: %2."
			).arg(
				_state.rawId
			).arg(error.type()));

		_state.state = State::Closed;
		clearHandshake();
		persist();
		syncPeer();
	}).send();
}

void Chat::sendAccept() {
	Expects(_state.state == State::Accepting);
	Expects(_state.key.size() == kKeySize);

	_requestId
		= session().api().request(
			MTPmessages_AcceptEncryption(
			MTP_inputEncryptedChat(
				MTP_int(_state.rawId),
				MTP_long(_state.accessHash)),
			MTP_bytes(_state.gaOrB),
			MTP_long(_state.keyFingerprint)
		)).done([=](const MTPEncryptedChat &result) {
		_requestId = 0;
		apply(result);
	}).fail([=](const MTP::Error &error) {
		_requestId = 0;
		if (error.type() == u"ENCRYPTION_ALREADY_ACCEPTED"_q) {
			becomeReady();
		} else {
			LOG(("SecretChats Error: acceptEncryption "
				"for %1 failed: %2."
				).arg(
					_state.rawId
				).arg(error.type()));
			_state.state = State::Closed;
			clearHandshake();
			persist();
			syncPeer();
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
	if (_state.state == State::Ready || _state.state == State::Closed) {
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
	clearHandshake();
	persist();
	syncPeer();

	LOG(("SecretChats Info: chat %1 is ready, key fingerprint %2."
		).arg(
			_state.rawId
		).arg(_state.keyFingerprint));

	sendNotifyLayer();
}

void Chat::sendNotifyLayer() {
	const auto randomId = allocateRandomId();
	const auto message = SecretApi::MTP_decryptedMessageService(
		MTP_long(randomId),
		SecretApi::MTP_decryptedMessageActionNotifyLayer(
			MTP_int(SecretApi::details::kCurrentLayer)));
	const auto seq = _state.outSeqNo;
	auto wrapper = BuildWrapper(_state, xIn(), message);
	enqueueAndSend({
		.seq = seq,
		.randomId = randomId,
		.service = true,
		.wrapper = std::move(wrapper),
	});
}

void Chat::sendText(const TextWithEntities &text) {
	Expects(_state.state == State::Ready);

	const auto randomId = allocateRandomId();
	const auto msgId = ++_state.lastMsgId;
	history()->addNewLocalMessage(
		{
			.id = MsgId(msgId),
			.flags = NewMessageFlags(_peer),
			.from = session().userPeerId(),
			.date = base::unixtime::now(),
		},
		text,
		MTP_messageMediaEmpty());

	const auto message = SecretApi::MTP_decryptedMessage(
		MTP_flags(SecretApi::MTPDdecryptedMessage::Flag(0)),
		MTP_long(randomId),
		MTP_int(_state.ttl),
		MTP_string(text.text),
		SecretApi::MTPDecryptedMessageMedia(),
		MTPVector<SecretApi::MTPMessageEntity>(),
		MTPstring(),
		MTPlong(),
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

void Chat::enqueueAndSend(OutboxOp &&op) {
	_state.outbox.push_back(std::move(op));
	persist();
	sendOp(_state.outbox.back());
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
	history->sendRequestId = op.service
		? session().api().request(
			MTPmessages_SendEncryptedService(
				inputChat(),
				MTP_long(randomId),
				MTP_bytes(data)
			)).done(done).fail(fail).afterRequest(
			history->sendRequestId
		).send()
		: session().api().request(MTPmessages_SendEncrypted(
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
	persist();
	if (const auto item = outboxItem(*op)) {
		item->markSent();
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
		bytes::set_with_const(
			bytes::make_detached_span(op.wrapper),
			gsl::byte());
	}
	_state.outbox.clear();
	_sendRetries.clear();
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
	_state.key = {};
	_state.keyFingerprint = 0;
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
	_state.key = {};
	_state.keyFingerprint = 0;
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

void Chat::sendDiscard() {
	using Flag = MTPmessages_DiscardEncryption::Flag;
	session().api().request(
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
	session().api().request(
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
	if (!_state.exponent.isEmpty()) {
		bytes::set_with_const(
			bytes::make_detached_span(_state.exponent),
			gsl::byte());
	}
	_state.dhPrime = {};
	_state.dhG = 0;
	_state.dhVersion = 0;
	_state.exponent = {};
	_state.gaOrB = {};
}

void Chat::persist() {
	_owner->saveState(_state);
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

void Chat::materializeHistory() {
	const auto history = session().data().history(_peer->id);
	history->setupLocalOnlyEntry();
	if (_state.date > 0 && !history->chatListTimeId()) {
		history->setChatListTimeId(_state.date);
	}
	history->updateChatListExistence();
}

} // namespace SecretChats
