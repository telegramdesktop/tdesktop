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
#include "storage/localimageloader.h"
#include "storage/storage_account.h"
#include "ui/toast/toast.h"

namespace SecretChats {
namespace {

using Queue = Storage::SecretChatQueue;

[[nodiscard]] size_t FileBytes(const FilePrepareResult &file) {
	auto size = size_t(file.content.size())
		+ size_t(file.thumbbytes.size())
		+ size_t(file.thumb.sizeInBytes())
		+ size_t(file.goodThumbnail.sizeInBytes())
		+ size_t(file.goodThumbnailBytes.size())
		+ size_t(file.caption.text.size()) * sizeof(QChar);
	for (const auto &part : file.fileparts) {
		size += part.size();
	}
	for (const auto &part : file.thumbparts) {
		size += part.size();
	}
	for (const auto &[id, thumb] : file.photoThumbs) {
		size += thumb.image.sizeInBytes() + thumb.bytes.size();
	}
	return size;
}

} // namespace

size_t EncryptedMessageBytes(const MTPEncryptedMessage &message) {
	return message.match([](const auto &data) {
		return size_t(data.vbytes().v.size()) + 128;
	});
}

void Instance::shutdown() {
	if (!std::exchange(_closing, true)) {
		_lifetime.destroy();
		_receivedQueueTimer.cancel();
		_qtsGapTimer.cancel();
		_resyncTimer.cancel();
		_deletionTimer.cancel();
		_session->local().cancelSecretChatJobs();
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

void Instance::postFile(
		not_null<SecretChatData*> peer,
		std::shared_ptr<FilePrepareResult> file) {
	if (_closing) {
		return;
	}
	const auto size = FileBytes(*file);
	const auto queued = _session->local().secretChatQueue().post(
		[=] { return sendFile(peer, file); },
		size,
		Queue::Kind::File);
	if (!queued) {
		Ui::Toast::Show(tr::lng_secret_message_not_saved(tr::now));
	}
}

void Instance::postUpdate(const MTPUpdate &update) {
	if (_closing) {
		return;
	}
	const auto observed = base::unixtime::now();
	const auto submit = [=] { return processUpdate(update, observed); };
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
		if ((!discard || !_resyncNeeded) && postControl(submit, 1024)) {
			return;
		}
		if (discard) {
			const auto &data = chat.c_encryptedChatDiscarded();
			const auto raw = data.vid().v;
			if (chatByRawId(raw)
				|| _session->local().hasStoredSecretChat(
					secretChatIdFromRawId(raw))) {
				_recoveryDiscards[raw] |= data.is_history_deleted();
			}
		}
		requestResync();
	} break;
	default:
		if (!postControl(submit, 1024)) {
			requestResync();
		}
		break;
	}
}

Task<> Instance::processUpdate(const MTPUpdate &update, TimeId observed) {
	switch (update.type()) {
	case mtpc_updateNewEncryptedMessage:
		return handleUpdate(update.c_updateNewEncryptedMessage());
	case mtpc_updateEncryptedChatTyping:
		return handleUpdate(update.c_updateEncryptedChatTyping());
	case mtpc_updateEncryption:
		return handleUpdate(update.c_updateEncryption());
	case mtpc_updateEncryptedMessagesRead:
		return handleUpdate(update.c_updateEncryptedMessagesRead(), observed);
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

void Instance::requestResync(int32 qts) {
	if (_closing) {
		return;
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
