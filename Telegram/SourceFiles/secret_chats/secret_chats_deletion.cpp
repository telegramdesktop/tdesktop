#include "api/api_updates.h"
#include "core/application.h"
#include "main/main_session.h"
#include "secret_chats/secret_chats_chat.h"
#include "secret_chats/secret_chats_instance.h"
#include "storage/storage_account.h"

namespace SecretChats {

void Instance::finishDeletion(
	Storage::DeletionResult result,
	bool userDeletion) {
	if (result.accepted()) {
		scheduleHintRefresh();
	}
	if (result.accepted() && userDeletion) {
		deliverDeletionActions();
	}
	if (result.accepted()
		&& result.advanced
		&& result.token != Storage::details::DeletionToken()) {
		const auto retried
			= _session->local().retrySecretChatDeletion();
		if (retried.advanced) {
			_deletionRetryDelay = kInitialDeletionRetryDelay;
		}
	}
	scheduleDeletionRetry();
}

bool Instance::deliverDeletionActions() {
	if (_deliveringDeletionActions
		|| _locked
		|| Core::App().passcodeLocked()) {
		_peerDeletionRetry = true;
		return false;
	}
	_deliveringDeletionActions = true;
	const auto guard
		= gsl::finally([&] { _deliveringDeletionActions = false; });
	_peerDeletionRetry = false;
	auto advanced = false;
	constexpr auto kDeliveryBatch = 256;
	auto delivered = 0;
	auto budgetReached = false;
	for (const auto &[id, chat] : _chats) {
		while (true) {
			if (delivered >= kDeliveryBatch) {
				_peerDeletionRetry = true;
				budgetReached = true;
				break;
			}
			const auto pending = _session->local().pendingPeerDeletions(
				chat->id());
			if (!pending) {
				_peerDeletionRetry = true;
				break;
			} else if (pending->empty()) {
				break;
			}
			auto failed = false;
			for (const auto &request : *pending) {
				if (delivered >= kDeliveryBatch) {
					_peerDeletionRetry = true;
					budgetReached = true;
					break;
				}
				const auto remaining = kDeliveryBatch - delivered;
				const auto partial
					= int(request.targets.size()) > remaining;
				auto sliced = request;
				if (partial) {
					sliced.targets.resize(remaining);
				}
				const auto done
					= (chat->state().state == State::Closed)
					? _session->local().consumePeerDeletion(sliced)
					: chat->sendDeletionAction(sliced);
				if (!done) {
					_peerDeletionRetry = true;
					failed = true;
					break;
				}
				advanced = true;
				delivered += int(sliced.targets.size());
				if (partial) {
					_peerDeletionRetry = true;
					budgetReached = true;
					break;
				}
			}
			if (failed || budgetReached) {
				break;
			}
			if (delivered >= kDeliveryBatch) {
				_peerDeletionRetry = true;
				budgetReached = true;
				break;
			}
		}
		if (budgetReached) {
			break;
		}
	}
	return advanced;
}

void Instance::scheduleChatStorageRetry(SecretChatId id) {
	_chatStorageRetries.emplace(id);
	scheduleDeletionRetry();
}

void Instance::scheduleDeletionRetry() {
	if (!_started || _locked || Core::App().passcodeLocked()
		|| _retryingDeletions) {
		return;
	}
	if (_session->local().secretChatDeletionPending()
		|| _inboundStorageRefused
		|| !_pendingMessages.empty()
		|| _peerDeletionRetry
		|| !_deferredInboundRetry.empty()
		|| !_unknownKeyRetry.empty()
		|| !_chatStorageRetries.empty()) {
		if (!_deletionTimer.isActive()
			|| _deletionTimer.remainingTime() > _deletionRetryDelay) {
			_deletionTimer.cancel();
			_deletionTimer.callOnce(_deletionRetryDelay);
		}
	} else if (!_deletionTimer.isActive()) {
		_deletionRetryDelay = kInitialDeletionRetryDelay;
	}
}

void Instance::retryDeletions() {
	if (Core::App().passcodeLocked() || !updatesAllowed()) {
		return;
	}
	_retryingDeletions = true;
	const auto guard = gsl::finally([&] { _retryingDeletions = false; });
	beginReplayPass();
	const auto replayPassGuard = gsl::finally([&] { endReplayPass(); });
	auto advanced = _session->local().retrySecretChatDeletion().advanced;
	for (const auto id : base::take(_chatStorageRetries)) {
		if (const auto chat = chatByRawId(rawIdFromSecretChatId(id))) {
			advanced |= chat->retryStorageOperations();
		}
	}
	advanced |= deliverDeletionActions();
	advanced |= retryDeferredInbound();
	advanced |= retryRefusedInbound();
	_retryingDeletions = false;
	_deletionRetryDelay = advanced
		? kInitialDeletionRetryDelay
		: std::min(_deletionRetryDelay * 2, 30000);
	scheduleDeletionRetry();
}

bool Instance::recordAccessible(SecretChatId id, MsgId msgId) const {
	const auto chat = chatByRawId(rawIdFromSecretChatId(id));
	return chat && chat->recordAccessible(msgId);
}

void Instance::retainRefusedDifference(
		const QVector<MTPEncryptedMessage> &messages,
		int32 stateQts) {
	const auto identity = [](const MTPEncryptedMessage &message) {
		return message.match(
			[](const auto &data) {
			return std::pair(
				data.vchat_id().v,
				data.vrandom_id().v);
		});
	};
	if (_refusedDifferenceDropped) {
		return;
	}
	for (const auto &message : messages) {
		if (!ranges::any_of(
			_refusedDifference,
			[&](const auto &existing) {
				return identity(
					existing) == identity(
					message);
			})) {
			if (_refusedDifference.size()
				>= Instance::kMaxRefusedInbound) {
				_refusedDifference = QVector<MTPEncryptedMessage>();
				_refusedDifferenceQts = -1;
				_refusedDifferenceDropped = true;
				return;
			}
			_refusedDifference.push_back(message);
		}
	}
	_refusedDifferenceQts = std::max(_refusedDifferenceQts, stateQts);
}

bool Instance::retryRefusedInbound() {
	if (!_inboundStorageRefused || !updatesAllowed()) {
		return false;
	}
	_inboundStorageRefused = false;
	beginReplayPass();
	const auto replayPassGuard = gsl::finally([&] { endReplayPass(); });
	constexpr auto kPendingRetryBatch = 256;
	auto admitted = 0;
	auto advanced = false;
	auto dropped = false;
	if (_refusedDifferenceDropped) {
		_refusedDifferenceDropped = false;
		dropped = true;
		_session->updates().getDifference();
	} else if (_refusedDifferenceQts >= 0) {
		auto messages = base::take(_refusedDifference);
		const auto qts = std::exchange(_refusedDifferenceQts, -1);
		applyDifference(messages, qts);
		advanced = !_inboundStorageRefused;
	}
	while (!_inboundStorageRefused
		&& !_pendingMessages.empty()
		&& (_qts < 0
			|| _pendingMessages.begin()->first == _qts
				+ 1)
		&& updatesAllowed()
		&& admitted < kPendingRetryBatch) {
		const auto i = _pendingMessages.begin();
		if (!admitLiveMessage(i->second, i->first)) {
			_inboundStorageRefused = true;
			break;
		}
		_pendingMessages.erase(i);
		advanced = true;
		++admitted;
	}
	if (advanced && !flushSecretChatsQts()) {
		_inboundStorageRefused = true;
	}
	if (!_pendingMessages.empty()
		&& !_inboundStorageRefused
		&& _qts >= 0
		&& _pendingMessages.begin()->first != _qts + 1
		&& !_qtsGapTimer.isActive()) {
		_qtsGapTimer.callOnce(kQtsGapWait);
	}
	if (!dropped
		&& !_inboundStorageRefused
		&& _pendingInitialDifferenceQts >= 0) {
		finishInitialDifference(_pendingInitialDifferenceQts);
		advanced = advanced || _pendingInitialDifferenceQts < 0;
	}
	if (_inboundStorageRefused || !_pendingMessages.empty()) {
		_session->updates().getDifference();
	}
	return advanced;
}

} // namespace SecretChats
