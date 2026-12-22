#include "api/api_updates.h"
#include "core/application.h"
#include "main/main_session.h"
#include "secret_chats/secret_chats_chat.h"
#include "secret_chats/secret_chats_instance.h"
#include "storage/storage_account.h"

namespace SecretChats {

Task<> Instance::finishDeletion(
	Storage::DeletionResult result,
	bool userDeletion) {
	const auto completion = Deletion::Finish(result, userDeletion);
	if (completion.deliver) {
		co_await deliverDeletionActions();
	}
	if (completion.retry) {
		const auto retried
			= co_await _session->local().retrySecretChatDeletion();
		if (retried.advanced) {
			_deletionRetryDelay = Deletion::kInitialRetryDelay;
		}
	}
	scheduleDeletionRetry();
}

Task<bool> Instance::deliverDeletionActions() {
	if (_deliveringDeletionActions || _locked) {
		_peerDeletionRetry = true;
		co_return false;
	}
	_deliveringDeletionActions = true;
	const auto guard
		= gsl::finally([&] { _deliveringDeletionActions = false; });
	_peerDeletionRetry = false;
	auto delivery = Deletion::Delivery();
	for (const auto &[id, chat] : _chats) {
		co_await delivery.deliver(
			chat->state(),
			[&]() -> Task<std::optional<Deletion::Requests>> {
				co_return co_await _session->local().pendingPeerDeletions(
					chat->id());
			},
			[&](const auto &request) -> Task<bool> {
				co_return co_await chat->sendDeletionAction(request);
			},
			[&](const auto &request) -> Task<bool> {
				co_return co_await _session->local().consumePeerDeletion(
					request);
			});
		_peerDeletionRetry |= delivery.retry();
		if (delivery.full()) {
			break;
		}
	}
	co_return delivery.advanced();
}

void Instance::scheduleChatStorageRetry(SecretChatId id) {
	_chatStorageRetries.emplace(id);
	scheduleDeletionRetry();
}

void Instance::scheduleDeletionRetry() {
	if (!_started || _locked || _retryingDeletions) {
		return;
	}
	if (_session->local().secretChatDeletionPending()
		|| _inboundStorageRefused
		|| !_pendingMessages.empty()
		|| _peerDeletionRetry
		|| _pendingDhConfig
		|| !_confirmedTombstones.empty()
		|| !_deferredInboundRetry.empty()
		|| !_unknownKeyRetry.empty()
		|| !_chatStorageRetries.empty()) {
		if (!_deletionTimer.isActive()
			|| _deletionTimer.remainingTime() > _deletionRetryDelay) {
			_deletionTimer.cancel();
			_deletionTimer.callOnce(_deletionRetryDelay);
		}
	} else if (!_deletionTimer.isActive()) {
		_deletionRetryDelay = Deletion::kInitialRetryDelay;
	}
}

Task<> Instance::retryDeletions() {
	if (!updatesAllowed()) {
		co_return;
	}
	_retryingDeletions = true;
	const auto guard = gsl::finally([&] { _retryingDeletions = false; });
	beginReplayPass();
	const auto replayPassGuard = gsl::finally([&] { endReplayPass(); });
	auto advanced
		= (co_await _session->local().retrySecretChatDeletion()).advanced;
	if (!_confirmedTombstones.empty()) {
		const auto [raw, request] = _confirmedTombstones.front();
		co_await retireTombstone(raw, request);
		advanced |= !_confirmedTombstones.contains(raw);
	}
	for (const auto id : base::take(_chatStorageRetries)) {
		if (const auto chat = chatByRawId(rawIdFromSecretChatId(id))) {
			advanced |= co_await chat->retryStorageOperations();
		} else if (_acceptances.contains(rawIdFromSecretChatId(id))) {
			advanced |= co_await saveAcceptance(rawIdFromSecretChatId(id));
		}
	}
	if (const auto config = base::take(_pendingDhConfig)) {
		co_await processDhConfig(*config);
		advanced = true;
	}
	advanced |= co_await deliverDeletionActions();
	if (!_differenceDiscards.empty()) {
		advanced |= co_await retryRefusedInbound();
		advanced |= co_await retryDeferredInbound();
	} else {
		advanced |= co_await retryDeferredInbound();
		advanced |= co_await retryRefusedInbound();
	}
	_retryingDeletions = false;
	_deletionRetryDelay = Deletion::RetryDelay(_deletionRetryDelay, advanced);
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
	const auto size = [](const MTPEncryptedMessage &message) {
		return message.match([](const auto &data) {
			return size_t(data.vbytes().v.size()) + 128;
		});
	};
	auto bytes = size_t(0);
	for (const auto &message : _refusedDifference) {
		bytes += size(message);
	}
	for (const auto &message : messages) {
		if (!ranges::any_of(
			_refusedDifference,
			[&](const auto &existing) {
				return identity(
					existing) == identity(
					message);
			})) {
			bytes += size(message);
			if (_refusedDifference.size() >= Instance::kMaxRefusedInbound
				|| bytes > Storage::SecretChatQueue::kMaxBytes) {
				_refusedDifference = QVector<MTPEncryptedMessage>();
				_refusedDifferenceQts = -1;
				_refusedDifferenceDropped = true;
				requestResync(stateQts);
				return;
			}
			_refusedDifference.push_back(message);
		}
	}
	_refusedDifferenceQts = std::max(_refusedDifferenceQts, stateQts);
}

Task<bool> Instance::retryRefusedInbound() {
	if (!_inboundStorageRefused || !updatesAllowed()) {
		co_return false;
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
		requestResync();
	} else if (_refusedDifferenceQts >= 0) {
		auto messages = base::take(_refusedDifference);
		const auto qts = std::exchange(_refusedDifferenceQts, -1);
		co_await applyDifference(messages, qts);
		advanced = !_inboundStorageRefused
			|| (!_differenceDiscards.empty() && !_replayPassBudget);
	}
	while (!_inboundStorageRefused
		&& !_pendingMessages.empty()
		&& (_qts < 0
			|| _pendingMessages.begin()->first == _qts
				+ 1)
		&& updatesAllowed()
		&& admitted < kPendingRetryBatch) {
		const auto i = _pendingMessages.begin();
		if (!co_await admitLiveMessage(i->second, i->first)) {
			_inboundStorageRefused = true;
			break;
		}
		_pendingMessages.erase(i);
		advanced = true;
		++admitted;
	}
	if (advanced) {
		if (!co_await flushSecretChatsQts()) {
			_inboundStorageRefused = true;
		}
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
		co_await finishInitialDifference(_pendingInitialDifferenceQts);
		advanced = advanced || _pendingInitialDifferenceQts < 0;
	}
	if (_inboundStorageRefused || !_pendingMessages.empty()) {
		_session->updates().getDifference();
	}
	co_return advanced;
}

} // namespace SecretChats
