#include "secret_chats/secret_chats_confirmations.h"

#include "base/unixtime.h"
#include "main/main_session.h"
#include "secret_chats/secret_chats_chat.h"
#include "secret_chats/secret_chats_instance.h"
#include "secret_chats/secret_chats_lifetime.h"
#include "storage/storage_account.h"

namespace SecretChats {
namespace {

[[nodiscard]] EnvelopeFile ReadEnvelope(const MTPEncryptedFile &file) {
	if (file.type() == mtpc_encryptedFileEmpty) {
		return {};
	}
	const auto &data = file.c_encryptedFile();
	return {
		.id = data.vid().v,
		.accessHash = uint64(data.vaccess_hash().v),
		.size = int64(data.vsize().v),
		.dcId = data.vdc_id().v,
		.fingerprint = data.vkey_fingerprint().v,
	};
}

} // namespace

Task<> Chat::applySentFile(
		uint64 randomId,
		TimeId date,
		const MTPEncryptedFile &file) {
	co_await finishSent(randomId, date, ReadEnvelope(file));
}

void Chat::deferConfirmation(
		const OutboxOp &op,
		TimeId date,
		std::optional<EnvelopeFile> file) {
	_pendingConfirmations.try_emplace(
		op.randomId,
		Confirmation{
			.seq = op.seq,
			.service = op.service,
			.date = date,
			.file = file,
		});
	_owner->scheduleChatStorageRetry(id());
}

void Chat::retainConfirmation(
		uint64 randomId,
		const MTPmessages_SentEncryptedMessage &result) {
	const auto &ops = state().outbox;
	const auto i = ranges::find(ops, randomId, &OutboxOp::randomId);
	if (i == end(ops) || i->sent) {
		return;
	}
	result.match([&](const MTPDmessages_sentEncryptedFile &data) {
		if (!i->service) {
			deferConfirmation(*i, data.vdate().v, ReadEnvelope(data.vfile()));
		}
	}, [&](const MTPDmessages_sentEncryptedMessage &data) {
		deferConfirmation(*i, data.vdate().v, std::nullopt);
	});
}

Task<bool> Chat::retryConfirmations() {
	if (_pendingConfirmations.empty()) {
		co_return false;
	}
	constexpr auto kMaxPerPass = size_t(16);
	const auto count = std::min(kMaxPerPass, _pendingConfirmations.size());
	auto ids = std::vector<uint64>(count);
	auto i = _pendingConfirmations.upper_bound(_confirmationCursor);
	for (auto &id : ids) {
		if (i == end(_pendingConfirmations)) {
			i = begin(_pendingConfirmations);
		}
		id = (i++)->first;
	}
	_confirmationCursor = ids.back();
	auto advanced = false;
	for (const auto randomId : ids) {
		const auto pending = _pendingConfirmations.take(randomId);
		const auto op = opByRandomId(randomId);
		if (!pending
			|| !op
			|| op->seq != pending->seq
			|| op->service != pending->service) {
			continue;
		}
		co_await finishSent(randomId, pending->date, pending->file);
		advanced |= !_pendingConfirmations.contains(randomId);
	}
	if (!_pendingConfirmations.empty()) {
		_owner->scheduleChatStorageRetry(id());
	} else {
		_confirmationCursor = 0;
	}
	co_return advanced;
}

Task<bool> Chat::storeSentChange(
		const OutboxOp &op,
		TimeId date,
		std::optional<EnvelopeFile> file,
		SentChange &change) {
	const auto msgId = op.msgId;
	const auto randomId = op.randomId;
	change.msgId = msgId;
	change.randomId = randomId;
	change.file = file.has_value();
	change.rejected = file && !file->id;
	const auto dated = !op.service && msgId > 0 && date > 0;
	if (file || dated) {
		const auto index = co_await ensureHead(msgId);
		if (index < 0) {
			if (co_await session().local().retryableSecretChatReadError()) {
				co_return false;
			}
		}
		const auto matched = (index >= 0)
			&& (_history[index].randomId == randomId);
		if (change.rejected) {
			if (!matched) {
				co_return true;
			}
			co_return co_await _owner->removeHistoryRecords(id(), { msgId });
		} else if (blockedByDeletion(msgId)) {
			co_return false;
		}
		if (matched
			&& (file || _history[index].date != date)
			&& !ExpiredAt(_history[index].destroyAt, base::unixtime::now())) {
			if (file) {
				co_await ensurePayloadAt(index);
				if (!_history[index].payloadLoaded
					|| _history[index].payloadUnreadable) {
					co_return false;
				}
			}
			change.record = _history[index];
			if (dated) {
				change.record->date = date;
			}
			if (file) {
				change.record->file = *file;
				if (!co_await writeRecord(*change.record, true)) {
					co_return false;
				}
			} else if (!co_await writeHead(*change.record)) {
				co_return false;
			}
		}
	}
	const auto head = cachedHead(msgId);
	if (!op.service && msgId > 0 && (!head || head->ttl > 0)) {
		const auto when = co_await session().local()
			.applyDeferredSecretChatDeadline(id(), msgId, randomId);
		if (!when) {
			co_return false;
		}
		change.deadline = *when;
	}
	co_return true;
}

Task<> Chat::publishSentChange(SentChange &change) {
	const auto msgId = change.msgId;
	const auto randomId = change.randomId;
	_pendingConfirmations.remove(randomId);
	_sendRetries.remove(randomId);
	if (change.rejected) {
		co_await dropSendingMedia(msgId, true);
		co_return;
	}
	if (change.record) {
		if (const auto current = cachedHead(msgId)
			; current && current->randomId == randomId) {
			std::swap(*current, *change.record);
		}
	}
	if (change.deadline) {
		co_await publishDeadlines({ { msgId, change.deadline } });
	}
	publishSent(msgId, randomId, change.file);
}

Task<bool> Chat::saveConfirmationsBeforeClose() {
	Expects(_protocol.active());
	if (_pendingConfirmations.empty()) {
		co_return true;
	}
	for (const auto &op : _state.outbox) {
		const auto i = _pendingConfirmations.find(op.randomId);
		if (i == end(_pendingConfirmations)
			|| op.service
			|| op.sent
			|| i->second.seq != op.seq
			|| i->second.service) {
			continue;
		}
		const auto change = std::make_shared<SentChange>();
		const auto &pending = i->second;
		if (!co_await storeSentChange(
				op,
				pending.date,
				pending.file,
				*change)) {
			co_return false;
		}
		_protocol.defer([=] { return publishSentChange(*change); });
	}
	co_return true;
}

Task<> Chat::finishSent(
		uint64 randomId,
		TimeId date,
		std::optional<EnvelopeFile> file) {
	const auto op = opByRandomId(randomId);
	if (!Outbox::CanFinish(op, file)) {
		co_return;
	}
	auto state = _state;
	const auto wipe = gsl::finally([&] { WipeState(state); });
	auto wrapper = base::expected<QByteArray, OutboxError>(QByteArray());
	if (op->storedCiphertext
		&& !(file && !file->id)
		&& op->seq >= state.hisInSeqNo) {
		wrapper = co_await readOutboxWrapper(*op);
		if (!wrapper && wrapper.error() == OutboxError::StorageUnavailable) {
			deferConfirmation(*op, date, file);
			co_return;
		}
	}
	const auto staged = Outbox::Finish(
		state,
		randomId,
		file,
		[&](const auto &) { return std::move(wrapper); });
	if (!staged) {
		deferConfirmation(*op, date, file);
		co_await failAndDiscard(u"Cannot load a sent outbox op."_q);
		co_return;
	}
	const auto retire = !*staged;
	auto change = SentChange();
	const auto committed = co_await session().local().secretChatTransaction(
		[&]() -> Task<bool> {
			if (!co_await storeSentChange(*op, date, file, change)) {
				co_return false;
			}
			auto updated = false;
			if (retire) {
				updated = co_await outboxLogRemove(randomId);
			} else {
				updated = co_await outboxLogUpdate(**staged);
			}
			if (!updated) {
				co_return false;
			}
			co_return co_await _owner->saveState(state);
		});
	if (!committed) {
		deferConfirmation(*op, date, file);
		co_return;
	}
	std::swap(_state, state);
	if (retire) {
		cancelSendRequests(randomId);
	}
	co_await publishSentChange(change);
}

} // namespace SecretChats
