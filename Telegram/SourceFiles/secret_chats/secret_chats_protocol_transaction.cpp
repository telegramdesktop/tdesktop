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

bool Chat::commitProtocolState(Fn<bool()> operation, bool *retryable) {
	auto &local = session().local();
	return _protocol.commit(
		this,
		_state,
		_sendRetries,
		operation,
		[this] { return persist(); },
		[&](const Fn<bool()> &apply) {
			return local.secretChatTransaction(apply, retryable);
		});
}

void Chat::afterProtocolCommit(Fn<void()> effect) {
	_protocol.afterCommit(std::move(effect));
}

bool Chat::retryStorageOperations() {
	const auto discard = std::exchange(_pendingDiscard, std::nullopt);
	if (discard
		&& !applyDiscarded(discard->deleteHistory, discard->notifyServer)
		&& _pendingDiscard) {
		return false;
	}
	const auto removals = base::take(_pendingRecordRemovals);
	for (const auto msgId : removals) {
		dropSendingMedia(msgId);
	}
	const auto failures = base::take(_pendingSendFailures);
	for (const auto randomId : failures) {
		failOutgoing(randomId);
	}
	const auto rekeyCommitted = commitPreparedRekey();
	const auto announced = announceLayerIfNeeded();
	const auto uploaded = retryUploadedFiles();
	return uploaded
		|| announced
		|| rekeyCommitted
		|| discard.has_value()
		|| (_pendingRecordRemovals.size() < removals.size())
		|| (_pendingSendFailures.size() < failures.size());
}

bool Chat::mergePendingDiscard(bool deleteHistory, bool notifyServer) {
	if (!_pendingDiscard) {
		return false;
	}
	_pendingDiscard->deleteHistory |= deleteHistory;
	_pendingDiscard->notifyServer |= notifyServer;
	return true;
}

void Chat::discard(bool deleteHistory) {
	if (mergePendingDiscard(deleteHistory, true)) {
		return;
	}
	auto retryable = false;
	if (closeChat(true, deleteHistory, &retryable)) {
		return;
	} else if (retryable) {
		_pendingDiscard = PendingDiscard{ deleteHistory, true };
		_owner->scheduleChatStorageRetry(id());
	} else {
		LOG(("SecretChats Error: could not persist discard for chat %1."
			).arg(rawId()));
	}
}

bool Chat::closeChat(
		bool notifyServer,
		bool deleteHistory,
		bool *retryable) {
	if (_state.state == State::Closed) {
		return commitProtocolState(
			[&] {
			const auto cleared = !deleteHistory
				|| clearHistory([&](Fn<bool()> clear) { return clear(); });
			if (!cleared) {
				return false;
			}
			_state.discardPending |= notifyServer;
			_state.discardWithHistory |= deleteHistory;
			wipeKeys();
			clearHandshake();
			afterProtocolCommit([=] {
				if (notifyServer) {
					sendDiscard();
				}
			});
			return true;
		},
			retryable);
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
	},
		retryable);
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
