#include "secret_chats/secret_chats_protocol_transaction.h"

#include "main/main_session.h"
#include "secret_chats/secret_chats_chat.h"
#include "secret_chats/secret_chats_instance.h"
#include "storage/storage_account.h"

namespace SecretChats {

void SetClosedState(
		ChatState &state,
		bool notifyServer,
		bool deleteHistory) {
	state.state = State::Closed;
	state.discardPending = notifyServer;
	state.discardWithHistory = deleteHistory;
}

bool Chat::commitProtocolState(Fn<bool()> operation) {
	auto &local = session().local();
	if (_afterProtocolCommit) {
		return local.secretChatTransaction([&] { return operation()
			&& persist(); });
	}
	auto previous = _state;
	const auto wipe = gsl::finally([&] { WipeState(previous); });
	auto retries = _sendRetries;
	auto effects = std::vector<Fn<void()>>();
	const auto committed = local.secretChatTransaction([&] {
		_afterProtocolCommit = &effects;
		const auto reset = gsl::finally([&] {
			_afterProtocolCommit = nullptr;
		});
		return operation() && persist();
	});
	if (!committed) {
		std::swap(_state, previous);
		std::swap(_sendRetries, retries);
		return false;
	}
	const auto weak = base::make_weak(this);
	for (auto &effect : effects) {
		if (!weak) {
			break;
		}
		effect();
	}
	return true;
}

void Chat::afterProtocolCommit(Fn<void()> effect) {
	if (_afterProtocolCommit) {
		_afterProtocolCommit->push_back(std::move(effect));
	} else {
		effect();
	}
}

void Chat::markClosed() {
	closeChat(false, false);
}

void Chat::discard(bool deleteHistory) {
	closeChat(true, deleteHistory);
}

bool Chat::closeChat(bool notifyServer, bool deleteHistory) {
	if (_state.state == State::Closed) {
		return !deleteHistory || flushHistory(false);
	}
	return commitProtocolState(
		[&] {
		SetClosedState(_state, notifyServer, deleteHistory);
		wipeKeys();
		clearHandshake();
		if (!wipeOutbox()
			|| !session().local().clearDeferredSecretMessages(id())
			|| (deleteHistory && !_owner->clearHistory(id()))) {
			return false;
		}
		afterProtocolCommit([=] {
			if (deleteHistory) {
				historyCleared();
			}
			syncPeer();
			if (notifyServer) {
				sendDiscard();
			}
		});
		return true;
	});
}

InboundAdmission Chat::failAndDiscard(const QString &reason) {
	LOG(("SecretChats Error: chat %1 failed: %2"
		).arg(_state.rawId)
		.arg(reason));
	return closeChat(
		true,
		false)
		? InboundAdmission::Accepted
		: InboundAdmission::RetryStorage;
}

} // namespace SecretChats
