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
#include "secret_chats/secret_chats_media.h"
#include "storage/details/storage_secret_chat_records.h"
#include "storage/storage_account.h"

namespace SecretChats {

using ChatHelpers::BuildWrapper;
using ChatHelpers::RecordEntities;

QByteArray Chat::outboxWrapper(const OutboxOp &op) const {
	return readOutboxWrapper(op).value_or(QByteArray());
}

auto Chat::readOutboxWrapper(const OutboxOp &op) const
-> base::expected<QByteArray, OutboxError> {
	if (!op.storedCiphertext) {
		return op.wrapper;
	}
	auto entry = session().local().readSecretChatOutboxEntry(
		id(),
		op.randomId);
	if (!entry) {
		return base::make_unexpected(
			session().local().retryableSecretChatReadError()
			? OutboxError::StorageUnavailable
			: OutboxError::Invalid);
	} else if (entry->isEmpty()) {
		return base::make_unexpected(OutboxError::Invalid);
	}
	auto stored = DeserializeOutboxOp(*entry);
	WipeAndClear(*entry);
	if (!stored
		|| stored->randomId != op.randomId
		|| stored->sent != op.sent
		|| !stored->wireEncrypted
		|| stored->inSeqNo != op.inSeqNo
		|| stored->seq != op.seq
		|| stored->msgId != op.msgId
		|| stored->service != op.service
		|| stored->file != op.file) {
		if (stored) WipeAndClear(stored->wrapper);
		return base::make_unexpected(OutboxError::Invalid);
	}
	return std::move(stored->wrapper);
}

bool Chat::serveResendRange(int32 first, int32 last, int retryDelay) {
	for (auto seq = int64(first); seq <= last; ++seq) {
		const auto i = ranges::find(_state.outbox, seq, &OutboxOp::seq);
		if (i == end(_state.outbox)) {
			return failAndDiscard(u"Cannot serve a resend request."_q)
				== InboundAdmission::Accepted;
		} else if (!i->service
			&& _pendingSendFailures.contains(i->randomId)) {
			continue;
		}
		const auto wrapper = outboxWrapper(*i);
		if (i->storedCiphertext && wrapper.isEmpty()) {
			deferResend(int32(seq), last, retryDelay);
			return true;
		}
		sendOpWithWrapper(*i, wrapper);
	}
	return true;
}

void Chat::deferResend(int32 first, int32 last, int delay) {
	const auto [i, added] = _deferredResends.emplace(first, last);
	if (!added) {
		i->second = std::max(i->second, last);
		return;
	}
	base::call_delayed(
		delay * 1000,
		[weak = base::make_weak(this), first, delay] {
		if (!weak) {
			return;
		}
		const auto remaining = weak->_deferredResends.take(first);
		if (remaining && weak->_state.state == State::Ready) {
			weak->serveResendRange(
				std::max(first, weak->_state.hisInSeqNo),
				*remaining,
				std::min(2 * delay, 30));
		}
	});
}

void Chat::finishSent(uint64 randomId, std::optional<EnvelopeFile> file) {
	const auto op = opByRandomId(randomId);
	if (!op || op->sent || (op->service && file)) {
		return;
	}
	const auto msgId = op->msgId;
	const auto rejectedFile = file && !file->id;
	auto state = _state;
	auto staged = ranges::find(
		state.outbox,
		randomId,
		&OutboxOp::randomId);
	Assert(staged != end(state.outbox));
	const auto retire = rejectedFile || staged->seq < state.hisInSeqNo;
	if (retire) {
		WipeAndClear(staged->wrapper);
		state.outbox.erase(staged);
	} else {
		if (staged->storedCiphertext) {
			staged->wrapper = outboxWrapper(*staged);
			staged->storedCiphertext = false;
			if (staged->wrapper.isEmpty()) {
				WipeState(state);
				failAndDiscard(u"Cannot load a sent outbox op."_q);
				return;
			}
		}
		staged->sent = true;
		if (file) {
			staged->file = {
				.kind = OutboxFileKind::Remote,
				.id = file->id,
				.accessHash = file->accessHash,
			};
		}
	}
	auto record = std::optional<HistoryRecord>();
	const auto found = file ? ensureHead(msgId) : -1;
	const auto index = (found >= 0 && _history[found].randomId == randomId)
		? found : -1;
	const auto rewrite = file
		&& !rejectedFile
		&& index >= 0
		&& recordAccessible(MsgId(msgId));
	if (rewrite) {
		ensurePayloadAt(index);
		if (_history[index].payloadLoaded
			&& !_history[index].payloadUnreadable) {
			record = _history[index];
			record->file = *file;
		}
	}
	const auto wipe = gsl::finally([&] {
		WipeState(state);
		if (record) {
			WipeRecord(*record);
		}
	});
	const auto committed = (!rewrite || record)
		&& session().local().secretChatTransaction([&] {
			if (rejectedFile
				&& index >= 0
				&& !_owner->removeHistoryRecords(
				id(),
				{ msgId })) {
				return false;
			}
			return (!record || writeRecord(*record, true))
				&& (retire ? outboxLogRemove(randomId)
					: outboxLogUpdate(*staged))
				&& _owner->saveState(state);
		});
	if (!committed) {
		const auto delay = std::min(
			++_sendRetries[randomId],
			30) * 1000;
		base::call_delayed(
			delay,
			[weak = base::make_weak(this), randomId,
			service = op->service, file] {
			const auto current = weak
				? weak->opByRandomId(randomId)
				: nullptr;
			if (current && current->service == service) {
				weak->finishSent(randomId, file);
			}
		});
		return;
	}
	std::swap(_state, state);
	_sendRetries.remove(randomId);
	if (retire) {
		cancelSendRequests(randomId);
	}
	if (rejectedFile) {
		dropSendingMedia(msgId, true);
		return;
	}
	auto materialized = std::optional<MaterializedMedia>();
	if (record) {
		std::swap(_history[index], *record);
		if (recordAccessible(MsgId(msgId))) {
			materialized = MaterializeMedia(
				&session(),
				_history[index],
				id());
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
