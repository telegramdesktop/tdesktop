#include "secret_chats/secret_chats_chat_outbox.h"

#include "api/api_common.h"
#include "apiwrap.h"
#include "base/call_delayed.h"
#include "base/unixtime.h"
#include "data/data_document.h"
#include "data/data_document_media.h"
#include "data/data_groups.h"
#include "data/data_media_types.h"
#include "data/data_photo.h"
#include "data/data_photo_media.h"
#include "data/data_secret_chat.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "history/history.h"
#include "history/history_item.h"
#include "history/history_item_components.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "secret_chats/secret_chats_chat.h"
#include "secret_chats/secret_chats_chat_helpers.h"
#include "secret_chats/secret_chats_encryption.h"
#include "secret_chats/secret_chats_entities.h"
#include "secret_chats/secret_chats_instance.h"
#include "secret_chats/secret_chats_lifetime.h"
#include "secret_chats/secret_chats_media.h"
#include "storage/details/storage_secret_chat_records.h"
#include "storage/storage_account.h"

namespace SecretChats {

using ChatHelpers::RecordEntities;

Task<QByteArray> Chat::outboxWrapper(const OutboxOp &op) const {
	co_return (co_await readOutboxWrapper(op)).value_or(QByteArray());
}

auto Chat::readOutboxWrapper(const OutboxOp &op) const
-> Task<base::expected<QByteArray, OutboxError>> {
	if (!op.storedCiphertext) {
		co_return op.wrapper;
	}
	auto entry = co_await session().local().readSecretChatOutboxEntry(
		id(),
		op.randomId);
	if (!entry) {
		co_return base::make_unexpected(
			co_await session().local().retryableSecretChatReadError()
			? OutboxError::StorageUnavailable
			: OutboxError::Invalid);
	} else if (entry->isEmpty()) {
		co_return base::make_unexpected(OutboxError::Invalid);
	}
	co_return Outbox::StoredWrapper(op, std::move(*entry));
}

bool Chat::finishRequest(uint64 randomId, mtpRequestId id) {
	const auto i = _sendRequests.find(randomId);
	if (i == end(_sendRequests) || !i->second.remove(id)) {
		return false;
	}
	if (i->second.empty()) {
		_sendRequests.erase(i);
	}
	return true;
}

Task<> Chat::sendStoredOp(uint64 randomId) {
	const auto op = opByRandomId(randomId);
	if (!op
		|| _state.state != State::Ready
		|| _pendingSendFailures.contains(randomId)) {
		co_return;
	}
	if (!op->storedCiphertext) {
		sendOp(*op);
		co_return;
	}
	const auto seq = op->seq;
	const auto service = op->service;
	const auto wrapper = co_await outboxWrapper(*op);
	const auto current = opByRandomId(randomId);
	if (!current
		|| current->seq != seq
		|| current->service != service
		|| _state.state != State::Ready) {
		co_return;
	}
	if (wrapper.isEmpty()) {
		deferResend(seq, seq, 1);
	} else {
		sendOpWithWrapper(*current, wrapper);
	}
}

Task<> Chat::resendUnsent() {
	auto pending = std::vector<uint64>();
	for (const auto &op : _state.outbox) {
		if (!op.sent && !_sendRequests.contains(op.randomId)) {
			pending.push_back(op.randomId);
		}
	}
	for (const auto randomId : pending) {
		co_await sendStoredOp(randomId);
	}
}

Task<bool> Chat::serveResendRange(int32 first, int32 last, int retryDelay) {
	for (auto seq = int64(first); seq <= last; ++seq) {
		const auto [op, skip] = Resend::Select(
			_state,
			int32(seq),
			_pendingSendFailures);
		if (!op) {
			co_return co_await failAndDiscard(
				u"Cannot serve a resend request."_q)
				== InboundAdmission::Accepted;
		} else if (skip) {
			continue;
		}
		const auto wrapper = co_await outboxWrapper(*op);
		if (op->storedCiphertext && wrapper.isEmpty()) {
			deferResend(int32(seq), last, retryDelay);
			co_return true;
		}
		sendOpWithWrapper(*op, wrapper);
	}
	co_return true;
}

void Chat::deferResend(int32 first, int32 last, int delay) {
	if (_resends.defer({ first, last })) {
		scheduleResend(first, delay);
	}
}

void Chat::scheduleResend(int32 first, int delay) {
	base::call_delayed(
		delay * 1000,
		[weak = base::make_weak(this), first, delay] {
		if (!weak) {
			return;
		}
		const auto queued = weak->post([=]() -> Task<> {
			if (const auto retry = weak->_resends.take(
					weak->_state,
					first,
					delay)) {
				co_await weak->serveResendRange(
					retry->range.first,
					retry->range.last,
					retry->delay);
			}
		});
		if (!queued) {
			weak->scheduleResend(first, std::min(delay * 2, 30));
		}
	});
}

Task<> Chat::finishSent(uint64 randomId, std::optional<EnvelopeFile> file) {
	const auto op = opByRandomId(randomId);
	if (!Outbox::CanFinish(op, file)) {
		co_return;
	}
	const auto msgId = op->msgId;
	const auto rejectedFile = file && !file->id;
	const auto retry = [&] {
		const auto delay = std::min(++_sendRetries[randomId], 30) * 1000;
		base::call_delayed(
			delay,
			[weak = base::make_weak(this), randomId,
			seq = op->seq, service = op->service, file] {
			if (weak) {
				weak->post([=]() -> Task<> {
					const auto current = weak->opByRandomId(randomId);
					if (current
						&& current->seq == seq
						&& current->service == service) {
						co_await weak->finishSent(randomId, file);
					}
				});
			}
		});
	};
	auto record = std::optional<HistoryRecord>();
	auto state = _state;
	const auto wipe = gsl::finally([&] {
		WipeState(state);
		if (record) {
			WipeRecord(*record);
		}
	});
	auto wrapper = base::expected<QByteArray, OutboxError>(QByteArray());
	if (op->storedCiphertext
		&& !rejectedFile
		&& op->seq >= state.hisInSeqNo) {
		wrapper = co_await readOutboxWrapper(*op);
		if (!wrapper && wrapper.error() == OutboxError::StorageUnavailable) {
			retry();
			co_return;
		}
	}
	const auto staged = Outbox::Finish(
		state,
		randomId,
		file,
		[&](const auto &) { return std::move(wrapper); });
	if (!staged) {
		co_await failAndDiscard(u"Cannot load a sent outbox op."_q);
		co_return;
	}
	const auto retire = !*staged;
	const auto found = file ? co_await ensureHead(msgId) : -1;
	if (file
		&& found < 0
		&& co_await session().local().retryableSecretChatReadError()) {
		retry();
		co_return;
	}
	const auto index = (found >= 0 && _history[found].randomId == randomId)
		? found : -1;
	if (file && !rejectedFile && blockedByDeletion(msgId)) {
		retry();
		co_return;
	}
	const auto rewrite = file
		&& !rejectedFile
		&& index >= 0
		&& !ExpiredAt(_history[index].destroyAt, base::unixtime::now());
	if (rewrite) {
		co_await ensurePayloadAt(index);
		if (_history[index].payloadLoaded
			&& !_history[index].payloadUnreadable) {
			record = _history[index];
			record->file = *file;
		}
	}
	const auto head = cachedHead(msgId);
	const auto checkDeadline = !op->service
		&& msgId > 0
		&& !rejectedFile
		&& (!head || head->ttl > 0);
	auto when = std::optional<TimeId>();
	const auto committed = (!rewrite || record)
		&& co_await session().local().secretChatTransaction([&]()
			-> Task<bool> {
			if (rejectedFile
				&& index >= 0
				&& !co_await _owner->removeHistoryRecords(
				id(),
				{ msgId })) {
				co_return false;
			}
			if (record && !co_await writeRecord(*record, true)) {
				co_return false;
			}
			if (checkDeadline) {
				when = co_await session().local()
					.applyDeferredSecretChatDeadline(id(), msgId, randomId);
				if (!when) {
					co_return false;
				}
			}
			co_return (retire ? co_await outboxLogRemove(randomId)
					: co_await outboxLogUpdate(**staged))
				&& co_await _owner->saveState(state);
		});
	if (!committed) {
		retry();
		co_return;
	}
	std::swap(_state, state);
	_sendRetries.remove(randomId);
	if (retire) {
		cancelSendRequests(randomId);
	}
	if (rejectedFile) {
		co_await dropSendingMedia(msgId, true);
		co_return;
	}
	if (record) {
		std::swap(_history[index], *record);
	}
	if (when && *when) {
		co_await publishDeadlines({ { msgId, *when } });
	}
	publishSent(msgId, randomId, file.has_value());
}

void Chat::refreshSentFiles() {
	for (const auto &[msgId, randomId] : base::take(_hiddenSentFiles)) {
		publishSent(msgId, randomId, true);
	}
}

void Chat::publishSent(int64 msgId, uint64 randomId, bool file) {
	auto materialized = std::optional<MaterializedMedia>();
	if (file) {
		const auto record = cachedHead(msgId);
		if (!record || record->randomId != randomId) {
			return;
		} else if (deletionRequested(msgId)) {
			_hiddenSentFiles[msgId] = randomId;
			return;
		} else if (!recordAccessible(MsgId(msgId))) {
			return;
		}
		if (record->payloadLoaded && record->file.valid()) {
			materialized = MaterializeMedia(&session(), *record, id());
		}
	}
	auto &data = session().data();
	if (const auto item = data.message(_peer->id, MsgId(msgId))) {
		item->markSent();
		if (const auto media = item->media(); file && media) {
			if (const auto photo = media->photo()) {
				photo->uploadingData = nullptr;
			} else if (const auto document = media->document()) {
				document->status = FileReady;
				document->uploadingData = nullptr;
			}
			if (materialized
				&& (TransferPreview(media->photo(), materialized->photo)
					|| TransferPreview(
						media->document(),
						materialized->document))) {
				scrubRecordMedia(HistoryRecord{ .msgId = msgId });
			}
			if (materialized && materialized->photo) {
				item->overrideMedia(
					std::make_unique<Data::MediaPhoto>(
						item,
						materialized->photo,
						Data::MediaPhoto::Args{
							.spoiler = media->hasSpoiler(),
						}));
			} else if (materialized && materialized->document) {
				item->overrideMedia(
					std::make_unique<Data::MediaFile>(
						item,
						materialized->document,
						Data::MediaFile::Args{
							.skipPremiumEffect = !session().premium(),
							.spoiler = media->hasSpoiler(),
						}));
			}
			data.groups().refreshMessage(item, true);
			data.requestItemViewRefresh(item);
		}
	}
}

} // namespace SecretChats
