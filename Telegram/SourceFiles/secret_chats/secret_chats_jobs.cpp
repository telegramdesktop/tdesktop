#include "secret_chats/secret_chats_jobs.h"

#include "api/api_common.h"
#include "api/api_updates.h"
#include "base/unixtime.h"
#include "core/application.h"
#include "data/data_secret_chat.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "secret_chats/secret_chats_chat.h"
#include "secret_chats/secret_chats_instance.h"
#include "storage/storage_account.h"
#include "ui/toast/toast.h"

namespace SecretChats {
namespace {

using Queue = Storage::SecretChatQueue;

} // namespace

void Instance::retainEncryption(const MTPEncryptedChat &chat) {
	const auto raw = chat.match([](const auto &data) {
		return data.vid().v;
	});
	const auto existing = _lockedEncryption.find(raw);
	if (existing != _lockedEncryption.end()) {
		if (existing->second.type() == mtpc_encryptedChatDiscarded) {
			return;
		}
	} else if (_lockedEncryption.size() >= Queue::kMaxJobs) {
		requestResync();
		return;
	}
	const auto size = chat.match(
		[](const MTPDencryptedChatRequested &data) {
			return data.vg_a().v.size();
		},
		[](const MTPDencryptedChat &data) {
			return data.vg_a_or_b().v.size();
		},
		[](const auto &) { return qsizetype(0); });
	if (size <= 256) {
		_lockedEncryption[raw] = chat;
	}
}

size_t EncryptedMessageBytes(const MTPEncryptedMessage &message) {
	return message.match([](const auto &data) {
		return size_t(data.vbytes().v.size()) + 128;
	});
}

void Instance::shutdown() {
	if (!std::exchange(_closing, true)) {
		_uploadQueue.reset();
		_lifetime.destroy();
		_receivedQueueTimer.cancel();
		_qtsGapTimer.cancel();
		_resyncTimer.cancel();
		_deletionTimer.cancel();
		_openRetryTimer.cancel();
		_session->local().cancelSecretChatJobs();
		_acceptances.clear();
		_pendingDhConfig.reset();
		_dhWaiters.clear();
	}
}

bool Instance::enqueue(Queue::Job action, size_t bytes) {
	return !_closing
		&& _session->local().secretChatQueue().post(std::move(action), bytes);
}

bool Instance::postControl(Queue::Job action, size_t bytes) {
	return !_closing
		&& _session->local().secretChatQueue().post(
		std::move(action),
		bytes,
		Queue::Kind::Control);
}

bool Instance::postView(Queue::Job action, size_t bytes) {
	return !_closing
		&& _session->local().secretChatQueue().post(
		std::move(action),
		bytes,
		Queue::Kind::View);
}

bool Instance::postDifference(Queue::Job action, size_t bytes) {
	return !_closing
		&& _session->local().secretChatQueue().post(
		std::move(action),
		bytes,
		Queue::Kind::Difference);
}

void Instance::post(Queue::Job action, size_t bytes) {
	if (!_closing && !postControl(std::move(action), bytes)) {
		LOG(("SecretChats Error: storage command queue is full."));
	}
}

void Instance::postUserAction(Queue::Job action) {
	if (!_closing && !postControl(std::move(action))) {
		Ui::Toast::Show(tr::lng_secret_action_busy(tr::now));
	}
}

void Instance::uploadFinished(
		FullMsgId id,
		const Api::RemoteFileInfo *info) {
	const auto raw = rawIdFromSecretChatId(peerToSecretChat(id.peer));
	if (const auto chat = chatByRawId(raw)) {
		const auto ok = info
			? chat->post([=, value = *info] {
				return chat->sendUploadedFile(id.msg.bare, value);
			})
			: chat->post([=] { return chat->failUploadedFile(id.msg.bare); });
		if (!ok) {
			chat->retainUpload(id.msg.bare, info);
		}
	}
}

void Instance::postUpdate(const MTPUpdate &update) {
	if (_closing) {
		return;
	}
	const auto observed = base::unixtime::now();
	const auto reading = update.type() == mtpc_updateEncryptedMessagesRead;
	const auto reader = reading
		? chatByRawId(update.c_updateEncryptedMessagesRead().vchat_id().v)
		: nullptr;
	const auto through = reader
		? std::optional(reader->state().lastMsgId)
		: std::nullopt;
	const auto submit = [=] {
		return processUpdate(update, observed, through);
	};
	switch (update.type()) {
	case mtpc_updateEncryptedChatTyping:
		if (!enqueue(submit)) {
			return;
		}
		break;
	case mtpc_updateNewEncryptedMessage: {
		const auto &data = update.c_updateNewEncryptedMessage();
		const auto bytes = EncryptedMessageBytes(data.vmessage());
		if (_resyncNeeded || !enqueueLive(data, bytes)) {
			requestResync(data.vqts().v);
		}
	} break;
	case mtpc_updateEncryption: {
		const auto &chat = update.c_updateEncryption().vchat();
		const auto discard = (chat.type() == mtpc_encryptedChatDiscarded);
		if (discard) {
			cancelAcceptance(chat.c_encryptedChatDiscarded().vid().v);
		}
		if ((!discard || !_resyncNeeded)
			&& (postControl(submit, 1024) || enqueue(submit, 1024))) {
			return;
		}
		if (discard) {
			const auto &data = chat.c_encryptedChatDiscarded();
			const auto raw = data.vid().v;
			if (chatByRawId(raw)
				|| _acceptances.contains(raw)
				|| _session->local().hasStoredSecretChat(
					secretChatIdFromRawId(raw))) {
				_recoveryDiscards[raw] |= data.is_history_deleted();
			}
		}
		requestResync();
	} break;
	case mtpc_updateEncryptedMessagesRead:
		if (!postControl(submit, 128)) {
			const auto &data = update.c_updateEncryptedMessagesRead();
			const auto retained = reader
				&& reader->deferReceipt({
					.maxDate = data.vmax_date().v,
					.readAt = observed,
					.through = *through,
				});
			if (!retained && !enqueue(submit, 128)) {
				requestResync();
			}
		}
		break;
	default: Unexpected("Secret chat update type.");
	}
}

void Instance::observeReceipts(const MTPUpdates &updates) {
	const auto inspect = [&](const MTPUpdate &entry) {
		if (entry.type() == mtpc_updateEncryptedMessagesRead) {
			postUpdate(entry);
		}
	};
	updates.match([&](const MTPDupdates &data) {
		for (const auto &entry : data.vupdates().v) {
			inspect(entry);
		}
	}, [&](const MTPDupdatesCombined &data) {
		for (const auto &entry : data.vupdates().v) {
			inspect(entry);
		}
	}, [&](const MTPDupdateShort &data) {
		inspect(data.vupdate());
	}, [](const auto &) {});
}

base::flat_map<int32, int64> Instance::receiptLimits(
		const MTPupdates_Difference &result) const {
	auto limits = base::flat_map<int32, int64>();
	const auto inspect = [&](const auto &data) {
		for (const auto &entry : data.vother_updates().v) {
			if (entry.type() != mtpc_updateEncryptedMessagesRead) {
				continue;
			}
			const auto &read = entry.c_updateEncryptedMessagesRead();
			const auto raw = read.vchat_id().v;
			if (const auto chat = chatByRawId(raw)) {
				limits.emplace(raw, chat->state().lastMsgId);
			}
		}
	};
	if (result.type() == mtpc_updates_differenceSlice) {
		inspect(result.c_updates_differenceSlice());
	} else if (result.type() == mtpc_updates_difference) {
		inspect(result.c_updates_difference());
	}
	return limits;
}

Task<> Instance::processUpdate(
		const MTPUpdate &update,
		TimeId observed,
		std::optional<int64> through) {
	switch (update.type()) {
	case mtpc_updateNewEncryptedMessage:
		return handleUpdate(update.c_updateNewEncryptedMessage());
	case mtpc_updateEncryptedChatTyping:
		return handleUpdate(update.c_updateEncryptedChatTyping());
	case mtpc_updateEncryption:
		return handleUpdate(update.c_updateEncryption());
	case mtpc_updateEncryptedMessagesRead: {
		const auto &data = update.c_updateEncryptedMessagesRead();
		if (!through) {
			const auto chat = chatByRawId(data.vchat_id().v);
			through = chat ? chat->lastMsgIdAtOpen() : 0;
		}
		return handleUpdate(data, observed, through);
	}
	}
	Unexpected("Secret chat update type.");
}

void Instance::retainUpdate(const MTPDupdateNewEncryptedMessage &data) {
	if (_pendingMessages.contains(data.vqts().v)) {
		return;
	}
	auto bytes = EncryptedMessageBytes(data.vmessage());
	for (const auto &[qts, message] : _pendingMessages) {
		bytes += EncryptedMessageBytes(message);
	}
	if (_pendingMessages.size() < kMaxRefusedInbound
		&& bytes <= Queue::kMaxBytes) {
		_pendingMessages.emplace(data.vqts().v, data.vmessage());
	} else {
		requestResync(data.vqts().v);
	}
}

uint64 Instance::recoveryRevision() const {
	return _resyncNeeded ? _recoveryRevision : 0;
}

bool Instance::delayDiscard(int32 raw, bool revoke) {
	if (!_resyncNeeded
		&& !_inboundStorageRefused
		&& _pendingMessages.empty()
		&& !_refusedDifferenceDropped) {
		if (_waitingForDifference) {
			_earlyClosedChats[raw] |= revoke;
			return true;
		}
		return false;
	}
	_recoveryDiscards[raw] |= revoke;
	requestResync(_refusedDifferenceQts);
	return true;
}

void Instance::requestResync(int32 qts) {
	if (_closing) {
		return;
	}
	if (!_pendingMessages.empty()) {
		qts = std::max(qts, _pendingMessages.back().first);
	}
	_recoveryQts = std::max(_recoveryQts, qts);
	++_recoveryRevision;
	if (std::exchange(_resyncNeeded, true)) {
		return;
	}
	const auto accepted = _session->local().secretChatQueue().post(
		[=]() -> Task<> {
			recoverUpdates();
			co_return;
		},
		0,
		Queue::Kind::Recovery);
	if (!accepted) {
		_resyncTimer.callOnce(kQtsGapWait);
	}
}

void Instance::recoverUpdates() {
	if (_closing || !_resyncNeeded || Core::Quitting()) {
		return;
	} else if (_locked || _session->updates().requestingDifference()) {
		_resyncTimer.callOnce(kQtsGapWait);
		return;
	}
	_session->updates().getDifference();
	_resyncTimer.callOnce(kQtsGapWait);
}

Task<> Instance::finishRecovery(uint64 revision) {
	if (!_resyncNeeded
		|| _closing
		|| !revision
		|| revision != _recoveryRevision
		|| _qts < _recoveryQts
		|| _inboundStorageRefused
		|| !_pendingMessages.empty()
		|| _refusedDifferenceDropped
		|| !updatesAllowed()) {
		co_return;
	}
	if (!_recoveryDiscards.empty()) {
		const auto delayed = base::take(_recoveryDiscards);
		co_await applyDifference({}, std::max(_qts, 0), delayed);
	}
	if (revision == _recoveryRevision && !_inboundStorageRefused) {
		_resyncTimer.cancel();
		_recoveryQts = -1;
		_resyncNeeded = false;
	}
}

} // namespace SecretChats
