#include "api/api_updates.h"
#include "core/application.h"
#include "main/main_session.h"
#include "secret_chats/secret_chats_chat.h"
#include "secret_chats/secret_chats_instance.h"
#include "storage/storage_account.h"

namespace SecretChats {

void Instance::finishDeletion(
		Storage::DeletionResult result,
		Chat *chat,
		QVector<MTPlong> randomIds) {
	if (chat
		&& !randomIds.empty()
		&& result.token != Storage::details::DeletionToken()) {
		const auto exists = ranges::any_of(
			_deletionHandoffs,
			[&](const auto &item) {
			return item.token == result.token;
		});
		if (!exists) {
			_deletionHandoffs.push_back(
				{
					result.token, base::make_weak(
					chat), chat->rawId(),
					std::move(randomIds) });
		}
	}
	deliverDeletionActions();
	if (result.accepted()
		&& result.advanced
		&& result.token != Storage::details::DeletionToken()) {
		const auto retried
			= _session->local().retrySecretChatDeletion();
		if (chat && chat->id().bare == retried.relocations.chatId) {
			chat->applyDeletionRelocations(retried.relocations);
		} else {
			applyDeletionRelocations(retried.relocations);
		}
		if (retried.advanced) {
			_deletionRetryDelay = 1000;
		}
	}
	scheduleDeletionRetry();
}

void Instance::deliverDeletionActions() {
	for (auto index = size_t(0); index < _deletionHandoffs.size();) {
		const auto progress
			= _session->local().secretChatDeletionProgress(
			_deletionHandoffs[index].token);
		if (!progress.accepted()) {
			++index;
			continue;
		}
		auto item = std::move(_deletionHandoffs[index]);
		_deletionHandoffs.erase(_deletionHandoffs.begin() + index);
		if (item.chat && chatByRawId(item.rawId) == item.chat.get()) {
			const auto sent = item.chat->sendDeletionAction(
				item.randomIds);
			if (!sent) {
				LOG(
					("SecretChats Error: deletion "
						"accepted locally but "
					"service "
					"enqueue failed for chat %1.").arg(
					item.rawId));
			}
		}
	}
}

Storage::DeletionHistoryRelocations Instance::restoreDeletionLocations(
		SecretChatId id) {
	return _session->local().restoreSecretChatDeletionLocations(id);
}

void Instance::applyDeletionRelocations(
		const Storage::DeletionHistoryRelocations &relocations) {
	if (relocations.records.empty()) {
		return;
	}
	if (const auto chat = chatByRawId(rawIdFromSecretChatId(
			SecretChatId{ relocations.chatId }))) {
		chat->applyDeletionRelocations(relocations);
	}
}

void Instance::scheduleDeletionRetry() {
	if (!_locked
		&& !Core::App().passcodeLocked()
		&& !_deletionTimer.isActive()
		&& (_session->local().secretChatDeletionPending()
			|| _inboundStorageRefused)) {
		_deletionTimer.callOnce(_deletionRetryDelay);
	}
}

void Instance::retryDeletions() {
	if (_locked || Core::App().passcodeLocked()) {
		return;
	}
	const auto result = _session->local().retrySecretChatDeletion();
	applyDeletionRelocations(result.relocations);
	deliverDeletionActions();
	retryRefusedInbound();
	_deletionRetryDelay = result.advanced
		? 1000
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
	for (const auto &message : messages) {
		if (!ranges::any_of(
			_refusedDifference,
			[&](const auto &existing) {
				return identity(
					existing) == identity(
					message);
			})) {
			_refusedDifference.push_back(message);
		}
	}
	_refusedDifferenceQts = std::max(_refusedDifferenceQts, stateQts);
}

void Instance::retryRefusedInbound() {
	if (!_inboundStorageRefused) {
		return;
	}
	_inboundStorageRefused = false;
	if (_refusedDifferenceQts >= 0) {
		auto messages = base::take(_refusedDifference);
		const auto qts = std::exchange(_refusedDifferenceQts, -1);
		applyDifference(messages, qts);
	}
	while (!_inboundStorageRefused
		&& !_pendingMessages.empty()
		&& (_qts < 0
			|| _pendingMessages.begin()->first == _qts
			+ 1)) {
		const auto i = _pendingMessages.begin();
		if (processMessage(
			i->second) == InboundAdmission::RetryStorage) {
			_inboundStorageRefused = true;
			break;
		}
		advanceQts(i->first);
		_pendingMessages.erase(i);
	}
	if (_inboundStorageRefused || !_pendingMessages.empty()) {
		_session->updates().getDifference();
	}
}

} // namespace SecretChats
