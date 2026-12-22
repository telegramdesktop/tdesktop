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
		const auto retryable = co_await session().local()
			.retryableSecretChatReadError();
		co_return base::make_unexpected(retryable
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
		|| _pendingConfirmations.contains(randomId)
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
		if (!op.sent
			&& !_sendRequests.contains(op.randomId)
			&& !_pendingConfirmations.contains(op.randomId)) {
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
		if (const auto head = cachedHead(msgId)
			; head && head->randomId == randomId && head->date > 0) {
			item->updateDate(head->date);
		}
		item->markSent();
		if (const auto media = item->media(); file && media) {
			auto preview = std::shared_ptr<Data::DocumentMedia>();
			if (const auto photo = media->photo()) {
				photo->uploadingData = nullptr;
			} else if (const auto document = media->document()) {
				if (document->uploadingData) {
					preview = document->uploadingData->playbackPreview;
				}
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
				const auto stored = materialized->document;
				if (preview
					&& stored->isSecretFile()
					&& _owner->fileAccessible(stored->id)) {
					const auto view = stored->activeMediaView();
					const auto bytes = view ? view->bytes() : QByteArray();
					if (!bytes.isEmpty()) {
						stored->setDataAndCache(bytes);
					}
				}
				item->overrideMedia(
					std::make_unique<Data::MediaFile>(
						item,
						materialized->document,
						Data::MediaFile::Args{
							.skipPremiumEffect = !session().premium(),
							.spoiler = media->hasSpoiler(),
						}));
			}
			if (const auto group = data.groups().find(item)) {
				const auto leader = group->items.front();
				if (leader != item) {
					data.requestItemViewRefresh(leader);
				}
			}
			data.requestItemViewRefresh(item);
		}
	}
}

} // namespace SecretChats
