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
	state.discardAfterReplay = false;
}

Task<bool> Chat::commitProtocolState(
		Fn<Task<bool>()> operation,
		bool *retryable) {
	auto &local = session().local();
	co_return co_await _protocol.commit(
		this,
		_state,
		_sendRetries,
		operation,
		[this]() -> Task<bool> { co_return co_await persist(); },
		[&](Fn<Task<bool>()> apply) -> Task<bool> {
			co_return co_await local.secretChatTransaction(apply, retryable);
		});
}

void Chat::afterProtocolCommit(Fn<void()> effect) {
	_protocol.afterCommit(std::move(effect));
}

Task<bool> Chat::retryStorageOperations() {
	if (_retryCacheCleanup) {
		scheduleCacheCleanup();
	}
	if (std::exchange(_retryResume, false)) {
		if (!_metadataChanges.empty()) {
			co_await saveMetadata();
		}
		if (!_pendingScrub.empty()) {
			co_await continueScrubDeletedRecords();
		}
		co_await resume();
		co_await scheduleTtlCheck();
	}
	if (std::exchange(_retryHistoryLoad, false)) {
		co_await continueHistoryLoad();
	}
	if (!_readingMarks && !_pendingReadMarks.empty()) {
		co_await drainReadMarks();
	}
	const auto pendingReads = _pendingReadReceipts.size();
	if (pendingReads) {
		co_await retryReceipts();
	}
	const auto discard = std::exchange(_pendingDiscard, std::nullopt);
	if (discard) {
		const auto closed = co_await applyDiscarded(
			discard->deleteHistory,
			discard->notifyServer);
		if (!closed && _pendingDiscard) {
			co_return false;
		}
	}
	if (const auto handshake = base::take(_pendingHandshake)) {
		if (_state.state != State::Closed) {
			co_await apply(*handshake);
			if (_pendingHandshake) {
				co_return false;
			}
		}
	}
	if (_retryInboxRead) {
		co_await restoreInboxRead();
		if (!_retryInboxRead) {
			co_await applyHistoryCounts();
		}
	}
	const auto removals = base::take(_pendingRecordRemovals);
	for (const auto msgId : removals) {
		co_await dropSendingMedia(msgId);
	}
	const auto failures = base::take(_pendingSendFailures);
	for (const auto randomId : failures) {
		co_await failOutgoing(randomId);
	}
	const auto confirmed = co_await retryConfirmations();
	const auto rekeyCommitted = co_await commitPreparedRekey();
	const auto announced = co_await announceLayerIfNeeded();
	const auto uploaded = co_await retryUploadedFiles();
	co_return uploaded
		|| confirmed
		|| _pendingReadReceipts.size() < pendingReads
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

Task<bool> Chat::deferDiscard(bool deleteHistory) {
	if (_state.discardAfterReplay
		&& (!deleteHistory || _state.discardWithHistory)) {
		co_return true;
	}
	co_return co_await commitProtocolState([&]() -> Task<bool> {
		_state.discardAfterReplay = true;
		_state.discardWithHistory |= deleteHistory;
		co_return true;
	});
}

Task<> Chat::discard(bool deleteHistory) {
	if (mergePendingDiscard(deleteHistory, true)) {
		co_return;
	}
	auto retryable = false;
	if (co_await closeChat(true, deleteHistory, &retryable)) {
		co_return;
	} else if (retryable) {
		_pendingDiscard = PendingDiscard{ deleteHistory, true };
		_owner->scheduleChatStorageRetry(id());
	} else {
		LOG(("SecretChats Error: could not persist discard for chat %1."
			).arg(rawId()));
	}
}

Task<bool> Chat::closeChat(
		bool notifyServer,
		bool deleteHistory,
		bool *retryable) {
	if (_state.discardAfterReplay) {
		deleteHistory |= _state.discardWithHistory;
	}
	if (_state.state == State::Closed) {
		co_return co_await commitProtocolState(
			[&]() -> Task<bool> {
			auto cleared = true;
			if (deleteHistory) {
				cleared = co_await clearHistory([&](Fn<Task<bool>()> clear)
					-> Task<bool> {
					co_return co_await clear();
				});
			}
			if (!cleared) {
				co_return false;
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
			co_return true;
		},
			retryable);
	}
	co_return co_await commitProtocolState(
		[&]() -> Task<bool> {
		if (!deleteHistory) {
			if (!co_await saveConfirmationsBeforeClose()) {
				co_return false;
			}
		}
		SetClosedState(_state, notifyServer, deleteHistory);
		wipeKeys();
		clearHandshake();
		if (!co_await wipeOutbox()) {
			co_return false;
		}
		if (!co_await session().local().clearDeferredSecretMessages(id())) {
			co_return false;
		}
		if (deleteHistory) {
			if (!co_await _owner->clearHistory(id())) {
				co_return false;
			}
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
		co_return true;
	},
		retryable);
}

Task<InboundAdmission> Chat::failAndDiscard(const QString &reason) {
	LOG(("SecretChats Error: chat %1 failed: %2"
		).arg(_state.rawId)
		.arg(reason));
	const auto closed = co_await closeChat(true, false);
	co_return closed
		? InboundAdmission::Accepted
		: InboundAdmission::RetryStorage;
}

} // namespace SecretChats
