/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "secret_chats/secret_chats_chat_history.h"

#include "base/unixtime.h"
#include "data/data_secret_chat.h"
#include "data/data_session.h"
#include "history/history_item.h"
#include "main/main_session.h"
#include "secret_chats/secret_chats_chat.h"
#include "secret_chats/secret_chats_chat_search.h"
#include "secret_chats/secret_chats_encryption.h"
#include "secret_chats/secret_chats_instance.h"
#include "secret_chats/secret_chats_lifetime.h"
#include "secret_chats/secret_chats_media_tl.h"
#include "secret_chats/secret_chats_outbox_revoke.h"
#include "secret_chats/secret_chats_search_text.h"
#include "storage/details/storage_secret_chat_log.h"
#include "storage/storage_account.h"

namespace SecretChats {
namespace {

#ifdef TDESKTOP_EXTERNAL_TEST_HOOKS
[[nodiscard]] bool SearchInjectPoint(const char *point) {
	const auto value = qEnvironmentVariable("TDESKTOP_SEARCH_INJECT");
	return value == QLatin1String(point);
}
#else
[[nodiscard]] bool SearchInjectPoint(const char *) {
	return false;
}
#endif

void ApplyHistoryPayload(HistoryRecord &record, const QByteArray &payload) {
	record.payloadLoaded = true;
	if (payload.isEmpty()) {
		LOG(
			("SecretChats Error: payload of record %1 is "
				"no longer "
			"readable.").arg(record.msgId));
		record.payloadUnreadable = true;
		return;
	}
	if (!ApplyPayload(record, payload)) {
		LOG(
			("SecretChats Error: could not parse "
				"the payload of "
			"record %1.").arg(record.msgId));
		record.payloadUnreadable = true;
	} else {
		record.payloadUnreadable = false;
	}
	if (record.viaBotName.size() > kMaxViaBotNameLength) {
		WipeAndClear(record.viaBotName);
	}
	RefreshMediaFlags(record);
}

} // namespace

std::optional<FileSecret> Chat::readFileSecret(
		Storage::details::DeletionTarget target,
		uint64 remoteId) const {
	auto record = readHead(target.msgId);
	if (!record
		|| record->randomId != target.randomId
		|| ExpiredAt(record->destroyAt, base::unixtime::now())
		|| session().local().secretChatRecordDenied(id(), target.msgId)) {
		return std::nullopt;
	}
	auto payloads = _owner->loadHistoryPayloads(
		id(),
		{{
		target.msgId,
		{
			.offset = record->payloadOffset,
			.seq = record->payloadSeq,
			.mac = record->payloadMac,
		},
	}});
	if (!payloads || payloads->empty()) {
		return std::nullopt;
	}
	const auto wipe = gsl::finally([&] {
		WipeRecord(*record);
		for (auto &payload : *payloads) {
			WipeAndClear(payload);
		}
	});
	ApplyHistoryPayload(*record, payloads->front());
	if (record->payloadUnreadable
		|| !record->file.valid()
		|| record->file.id != remoteId) {
		return std::nullopt;
	}
	const auto media = ParseMedia(record->mediaTl);
	auto fields = media ? ReadFileFields(*media) : std::nullopt;
	if (!fields) {
		return std::nullopt;
	}
	return FileSecret{
		.key = std::move(fields->key),
		.iv = std::move(fields->iv),
		.size = fields->size,
	};
}

void Chat::ensurePayloadAt(int index) {
	ensurePayloads(index, index);
}

void Chat::ensurePayloads(int from, int till) {
	const auto total = int(_history.size());
	from = std::max(from, 0);
	till = std::min(till, total - 1);
	if (from > till) {
		return;
	}
	auto indexes = std::vector<int>();
	indexes.reserve(till - from + 1);
	for (auto i = from; i <= till; ++i) {
		indexes.push_back(i);
	}
	ensurePayloadsAt(indexes);
}

void Chat::ensureExpiredMediaFiles(const std::vector<int> &indexes) {
	auto requests = std::vector<std::pair<
		int64,
		Storage::details::SecretChatLogLocation>>();
	auto wanted = std::vector<int>();
	requests.reserve(indexes.size());
	wanted.reserve(indexes.size());
	for (const auto index : indexes) {
		if (index < 0 || index >= int(_history.size())) {
			continue;
		}
		const auto &record = _history[index];
		if (!record.hasMedia
			|| record.payloadLoaded
			|| record.file.valid()
			|| record.expiredMediaAttempted) {
			continue;
		}
		requests.push_back({
			record.msgId,
			{
				.offset = record.payloadOffset,
				.seq = record.payloadSeq,
				.mac = record.payloadMac,
			},
		});
		wanted.push_back(index);
	}
	if (requests.empty()) {
		return;
	}
	auto payloads = _owner->loadHistoryPayloads(id(), requests);
	if (!payloads) {
		LOG(("SecretChats Error: could not read payloads of chat %1."
			).arg(_state.rawId));
		return;
	}
	for (auto j = 0; j != int(wanted.size()); ++j) {
		auto &record = _history[wanted[j]];
		auto cleanup = HistoryRecord();
		cleanup.msgId = record.msgId;
		ApplyHistoryPayload(
			cleanup,
			(j < int(payloads->size())) ? payloads->at(j) : QByteArray());
		record.file = cleanup.file;
		record.expiredMediaAttempted = true;
		WipeRecordPayload(cleanup);
	}
	for (auto &payload : *payloads) {
		WipeAndClear(payload);
	}
}

void Chat::ensureExpiredMediaFile(int index) {
	ensureExpiredMediaFiles({ index });
}

void Chat::ensurePayloadsAt(
		const std::vector<int> &indexes) {
	constexpr auto kBatch = 256;
	auto requests = std::vector<std::pair<
		int64,
		Storage::details::SecretChatLogLocation>>();
	auto wanted = std::vector<int>();
	requests.reserve(std::min(kBatch, int(indexes.size())));
	wanted.reserve(std::min(kBatch, int(indexes.size())));
	const auto flush = [&]() -> bool {
		if (requests.empty()) {
			return true;
		}
		auto batch = std::exchange(requests, {});
		auto batchIndexes = std::exchange(wanted, {});
		auto payloads = _owner->loadHistoryPayloads(id(), batch);
		if (!payloads) {
			LOG(("SecretChats Error: could not read payloads of chat %1."
				).arg(_state.rawId));
			return false;
		}
		applyPayloads(batchIndexes, *payloads);
		for (auto &payload : *payloads) {
			WipeAndClear(payload);
		}
		return true;
	};
	for (const auto index : indexes) {
		if (index < 0 || index >= int(_history.size())) {
			continue;
		}
		auto &record = _history[index];
		if (ExpiredAt(
				record.destroyAt,
				base::unixtime::now())) {
			WipeRecordPayload(record);
			continue;
		} else if (record.payloadLoaded) {
			continue;
		}
		requests.push_back({
			record.msgId,
			{
				.offset = record.payloadOffset,
				.seq = record.payloadSeq,
				.mac = record.payloadMac,
			},
		});
		wanted.push_back(index);
		if (int(requests.size()) == kBatch && !flush()) {
			return;
		}
	}
	(void)flush();
}

void Chat::applyPayloads(
		const std::vector<int> &indexes,
		const std::vector<QByteArray> &payloads) {
	auto readabilityChanged = false;
	for (auto j = 0; j != int(indexes.size()); ++j) {
		auto &record = _history[indexes[j]];
		if (ExpiredAt(
				record.destroyAt,
				base::unixtime::now())) {
			WipeRecordPayload(record);
			continue;
		}
		const auto wasUnreadable = record.payloadUnreadable;
		ApplyHistoryPayload(
			record,
			(j < int(payloads.size())) ? payloads[j] : QByteArray());
		readabilityChanged = readabilityChanged
			|| (record.payloadUnreadable != wasUnreadable);
		if (!record.payloadUnreadable
			&& _retainedUnreadableHidden.contains(record.msgId)) {
			_retainedUnreadableHidden.remove(record.msgId);
			readabilityChanged = true;
		}
	}
	if (readabilityChanged) {
		invalidateSearchCache();
	}
}

bool Chat::collectReadDeadlines(
		const std::vector<HistoryRecord> &heads,
		TimeId readAt,
		bool outbound,
		base::flat_map<int64, TimeId> &deadlines) {
	const auto append = [&](const HistoryRecord &record) {
		if (const auto deadline = Ttl::ReadDeadline(
				record,
				readAt,
				outbound)) {
			deadlines.emplace(record.msgId, *deadline);
		}
	};
	auto requests = std::vector<std::pair<
		int64,
		Storage::details::SecretChatLogLocation>>();
	auto wanted = std::vector<int>();
	requests.reserve(heads.size());
	wanted.reserve(heads.size());
	for (auto i = 0; i != int(heads.size()); ++i) {
		const auto &head = heads[i];
		if (outbound && OutboxSendStatus(_state, head) != MessageFlag()) {
			continue;
		}
		if (const auto cached = cachedHead(head.msgId)) {
			if (cached->payloadLoaded) {
				append(*cached);
				continue;
			}
		}
		requests.push_back({
			head.msgId,
			{
				.offset = head.payloadOffset,
				.seq = head.payloadSeq,
				.mac = head.payloadMac,
			},
		});
		wanted.push_back(i);
	}
	if (requests.empty()) {
		return true;
	}
	auto payloads = _owner->loadHistoryPayloads(id(), requests);
	if (!payloads) {
		return false;
	}
	const auto wipe = gsl::finally([&] {
		for (auto &payload : *payloads) {
			WipeAndClear(payload);
		}
	});
	for (auto i = 0; i != int(wanted.size()); ++i) {
		auto record = heads[wanted[i]];
		const auto wipeRecord = gsl::finally([&] { WipeRecord(record); });
		ApplyHistoryPayload(
			record,
			(i < int(payloads->size())) ? payloads->at(i) : QByteArray());
		if (const auto cached = cachedHead(record.msgId)) {
			if (cached->payloadUnreadable != record.payloadUnreadable) {
				cached->payloadUnreadable = record.payloadUnreadable;
				invalidateSearchCache();
			}
		}
		append(record);
	}
	return true;
}

void Chat::unloadPayloadAt(int index) {
	auto &record = _history[index];
	if (!record.payloadLoaded) {
		return;
	}
	WipeAndClear(record.text);
	WipeAndClear(record.entitiesTl);
	WipeAndClear(record.mediaTl);
	WipeAndClear(record.viaBotName);
	record.externalStickerVerified = false;
	record.payloadLoaded = false;
}

void Chat::unloadPayloads() {
	for (auto i = 0; i != int(_history.size()); ++i) {
		unloadPayloadAt(i);
	}
}

bool Chat::writeHead(const HistoryRecord &record) {
	return _owner->writeHead(
		id(),
		record.msgId,
		SerializeHead(record));
}

bool Chat::writeRecord(HistoryRecord &record, bool update) {
	if (record.payloadUnreadable) {
		return false;
	}
	RefreshMediaFlags(record);
	auto folded = Searchable(record, base::unixtime::now())
		? Search::Fold(record.text)
		: QString();
	auto plain = SerializePayload(record);
	const auto wipe = gsl::finally([&] {
		WipeAndClear(plain);
		WipeAndClear(folded);
	});
	auto location
		= std::optional<Storage::details::SecretChatLogLocation>();
	const auto saved = session().local().secretChatTransaction(
		[&] {
		location = _owner->writeHistoryPayload(
			id(),
			record.msgId,
			plain,
			update);
		if (!location
			|| SearchInjectPoint("payload-slot")
			|| !session().local().indexSecretChatMessage(
				id(),
				record.msgId,
				folded)
			|| SearchInjectPoint("slot-head")) {
			return false;
		}
		auto head = record;
		head.payloadLoaded = true;
		head.payloadOffset = location->offset;
		head.payloadSeq = location->seq;
		head.payloadMac = location->mac;
		return writeHead(head);
	});
	if (saved) {
		record.payloadLoaded = true;
		record.payloadOffset = location->offset;
		record.payloadSeq = location->seq;
		record.payloadMac = std::move(location->mac);
		record.expiredMediaAttempted = false;
		invalidateSearchCache();
	}
	return saved;
}

auto Chat::queryHeads(HeadQuery query) const
-> std::optional<std::vector<HistoryRecord>> {
	const auto rows = session().local().querySecretChatHeads(id(), query);
	if (!rows) {
		return std::nullopt;
	}
	auto result = std::vector<HistoryRecord>();
	result.reserve(rows->size());
	for (const auto &row : *rows) {
		auto record = DeserializeHead(row.value);
		if (!record || record->msgId != row.id) {
			return std::nullopt;
		}
		record->unread = !record->out
			&& !record->ttlChange
			&& !record->screenshot
			&& record->msgId > _state.inboxReadTillId;
		result.push_back(std::move(*record));
	}
	return result;
}

std::optional<HistoryRecord> Chat::readHead(int64 msgId) const {
	auto rows = queryHeads({ .first = msgId, .last = msgId, .limit = 1 });
	return (rows && !rows->empty())
		? std::make_optional(std::move(rows->front()))
		: std::nullopt;
}

const HistoryRecord *Chat::cachedHead(int64 msgId) const {
	const auto i = ranges::lower_bound(
		_history,
		msgId,
		ranges::less(),
		&HistoryRecord::msgId);
	return (i != end(_history) && i->msgId == msgId) ? &*i : nullptr;
}

HistoryRecord *Chat::cachedHead(int64 msgId) {
	return const_cast<HistoryRecord *>(
		std::as_const(*this).cachedHead(msgId));
}

int Chat::cacheHead(HistoryRecord record) {
	const auto i = ranges::lower_bound(
		_history,
		record.msgId,
		ranges::less(),
		&HistoryRecord::msgId);
	const auto index = int(i - begin(_history));
	if (i == end(_history) || i->msgId != record.msgId) {
		if (!record.ttlChange && !record.screenshot) {
			_randomIdToMsgId[record.randomId] = record.msgId;
		}
		_history.insert(i, std::move(record));
		_evictValid = false;
		if (_windowLo >= 0 && index <= _windowLo) {
			++_windowLo;
			++_windowHi;
		} else if (_windowHi >= index) {
			++_windowHi;
		}
	}
	return index;
}

int Chat::ensureHead(int64 msgId) {
	if (const auto cached = cachedHead(msgId)) {
		return int(cached - _history.data());
	} else if (auto record = readHead(msgId)) {
		return cacheHead(std::move(*record));
	}
	return -1;
}

bool Chat::recordMatches(int64 msgId, uint64 randomId) const {
	if (const auto cached = cachedHead(msgId)) {
		return cached->randomId == randomId;
	}
	const auto record = readHead(msgId);
	return record && record->randomId == randomId;
}

int Chat::totalHistoryCount() const {
	return session().local().countSecretChatHeads(id(), {}).value_or(0);
}

void Chat::updateUnreadFlags() {
	for (auto &record : _history) {
		record.unread = !record.out
			&& !record.ttlChange
			&& !record.screenshot
			&& (record.msgId > _state.inboxReadTillId);
	}
}

void Chat::loadHistoryRecords() {
	if (_historyLoading) {
		return;
	}
	if (!_state.inboxReadKnown) {
		const auto read = queryHeads({
			.filter = HeadFilter::StoredRead,
			.limit = 1,
			.newestFirst = true,
		});
		if (read && !read->empty()) {
			_state.inboxReadTillId = read->front().msgId;
			_state.inboxReadKnown = true;
			persist();
		}
	}
	_historyLoading = true;
	_historyLoadFirst = 1;
	continueHistoryLoad();
}

void Chat::continueHistoryLoad() {
	constexpr auto kPageLimit = 1024;
	constexpr auto kChunkLimit = 256;
	auto unfinished = queryHeads({
		.filter = HeadFilter::UnfinishedUpload,
		.first = _historyLoadFirst,
		.limit = kPageLimit,
	});
	if (!unfinished || unfinished->empty()) {
		_historyLoading = false;
		return;
	}
	const auto pageSize = int(unfinished->size());
	auto outboxIds = base::flat_set<int64>();
	outboxIds.reserve(_state.outbox.size());
	for (const auto &op : _state.outbox) {
		outboxIds.emplace(op.msgId);
	}
	auto droppable = std::vector<HistoryRecord>();
	droppable.reserve(kChunkLimit);
	auto examinedLast = int64(0);
	auto examinedAll = true;
	for (auto &record : *unfinished) {
		examinedLast = record.msgId;
		if (record.sendFailed
			|| outboxIds.find(record.msgId) != end(outboxIds)) {
			continue;
		}
		droppable.push_back(std::move(record));
		if (int(droppable.size()) == kChunkLimit) {
			examinedAll = false;
			break;
		}
	}
	if (!droppable.empty()) {
		auto liveItem = std::vector<char>();
		liveItem.reserve(droppable.size());
		auto msgIds = std::vector<int64>();
		msgIds.reserve(droppable.size());
		for (const auto &record : droppable) {
			msgIds.push_back(record.msgId);
			const auto item = session().data().message(
				_peer->id,
				MsgId(record.msgId));
			liveItem.push_back(item ? char(1) : char(0));
			if (item && item->isSending()) {
				item->sendFailed();
			}
		}
		for (auto j = 0; j != int(droppable.size()); ++j) {
			if (liveItem[j] && !cachedHead(droppable[j].msgId)) {
				(void)cacheHead(droppable[j]);
			}
		}
		auto payloadIndexes = std::vector<int>();
		for (auto j = 0; j != int(droppable.size()); ++j) {
			if (!liveItem[j]) {
				continue;
			}
			if (const auto cached = cachedHead(droppable[j].msgId)) {
				payloadIndexes.push_back(int(cached - _history.data()));
			}
		}
		ensurePayloadsAt(payloadIndexes);
		if (!_owner->removeHistoryRecords(id(), msgIds)) {
			for (const auto msgId : msgIds) {
				_pendingRecordRemovals.emplace(msgId);
			}
			_owner->scheduleChatStorageRetry(id());
		} else {
			auto cachedFlags = std::vector<char>(droppable.size(), 0);
			auto cachedIndexes = std::vector<int>();
			for (auto j = 0; j != int(droppable.size()); ++j) {
				if (const auto cached = cachedHead(droppable[j].msgId)) {
					cachedFlags[j] = 1;
					cachedIndexes.push_back(int(cached - _history.data()));
				}
			}
			ranges::sort(cachedIndexes);
			for (auto n = int(cachedIndexes.size()); n > 0; --n) {
				auto &record = _history[cachedIndexes[n - 1]];
				_randomIdToMsgId.remove(record.randomId);
				scrubRecordMedia(record);
				WipeRecord(record);
				eraseRecordAt(cachedIndexes[n - 1]);
			}
			for (auto j = 0; j != int(droppable.size()); ++j) {
				if (cachedFlags[j]) {
					continue;
				}
				scrubRecordMedia(droppable[j]);
				WipeRecord(droppable[j]);
			}
			invalidateSearchCache();
		}
	}
	if (examinedAll && pageSize < kPageLimit) {
		_historyLoading = false;
		return;
	}
	_historyLoadFirst = examinedLast + 1;
	crl::on_main([weak = base::make_weak(this)] {
		if (weak) {
			weak->continueHistoryLoad();
		}
	});
}

void Chat::loadAllHeadsForTest() {
	if (_allHeadsForTest) {
		return;
	}
	constexpr auto kPageLimit = 1024;
	auto first = int64(1);
	while (true) {
		auto heads = queryHeads({
			.first = first,
			.limit = kPageLimit,
		});
		if (!heads) {
			return;
		} else if (heads->empty()) {
			break;
		}
		const auto last = heads->back().msgId;
		for (auto &head : *heads) {
			(void)cacheHead(std::move(head));
		}
		first = last + 1;
	}
	_allHeadsForTest = true;
}

std::vector<HistoryRecord> Chat::records() const {
	return _history;
}

void Chat::loadAllPayloadsForTest() {
	loadAllHeadsForTest();
	constexpr auto kChunk = 256;
	for (auto lo = 0; lo < int(_history.size()); lo += kChunk) {
		const auto hi = std::min(
			lo + kChunk,
			int(
			_history.size()))
			- 1;
		ensurePayloads(lo, hi);
	}
}

void Chat::unloadAllPayloadsForTest() {
	unloadPayloads();
	_allHeadsForTest = false;
}

auto Chat::recordPreviews(const std::vector<MsgId> &msgIds)
-> std::vector<RecordPreview> {
	struct Pending {
		int index = 0;
		HistoryRecord record;
	};
	auto result = std::vector<RecordPreview>(msgIds.size());
	auto deadlines = std::vector<TimeId>(msgIds.size(), 0);
	auto pending = std::vector<Pending>();
	auto duplicates = std::vector<std::pair<int, int>>();
	const auto now = base::unixtime::now();
	for (auto i = 0; i != int(msgIds.size()); ++i) {
		const auto msgId = msgIds[i].bare;
		if (session().local().secretChatRecordDenied(id(), msgId)) {
			continue;
		}
		const auto cached = cachedHead(msgId);
		if (cached) {
			deadlines[i] = cached->destroyAt;
		}
		if (cached && ExpiredAt(cached->destroyAt, now)) {
			continue;
		} else if (cached && cached->payloadLoaded) {
			result[i] = {
				.valid = true,
				.date = cached->date,
				.out = cached->out,
				.text = cached->text,
			};
			continue;
		}
		auto existing = -1;
		for (const auto &entry : pending) {
			if (entry.record.msgId == msgId) {
				existing = entry.index;
				break;
			}
		}
		if (existing >= 0) {
			duplicates.push_back({ i, existing });
			continue;
		}
		auto record = cached
			? std::make_optional(*cached)
			: readHead(msgId);
		if (!record || ExpiredAt(record->destroyAt, now)) {
			continue;
		}
		deadlines[i] = record->destroyAt;
		pending.push_back({ i, std::move(*record) });
	}
	constexpr auto kBatch = 256;
	for (auto begin = 0; begin < int(pending.size()); begin += kBatch) {
		const auto end = std::min(begin + kBatch, int(pending.size()));
		auto requests = std::vector<std::pair<
			int64,
			Storage::details::SecretChatLogLocation>>();
		requests.reserve(end - begin);
		for (auto j = begin; j != end; ++j) {
			const auto &record = pending[j].record;
			requests.push_back({
				record.msgId,
				{
					.offset = record.payloadOffset,
					.seq = record.payloadSeq,
					.mac = record.payloadMac,
				},
			});
		}
		auto payloads = _owner->loadHistoryPayloads(id(), requests);
		if (!payloads) {
			LOG(("SecretChats Error: could not read payloads of chat %1."
				).arg(_state.rawId));
		}
		for (auto j = begin; j != end; ++j) {
			auto &entry = pending[j];
			auto &preview = result[entry.index];
			preview.valid = true;
			preview.date = entry.record.date;
			preview.out = entry.record.out;
			if (payloads
				&& !ExpiredAt(
					entry.record.destroyAt,
					base::unixtime::now())) {
				ApplyHistoryPayload(
					entry.record,
					(j - begin < int(payloads->size()))
						? payloads->at(j - begin)
						: QByteArray());
				preview.text = ExpiredAt(
					entry.record.destroyAt,
					base::unixtime::now())
					? QString()
					: std::move(entry.record.text);
			}
			WipeRecord(entry.record);
		}
		if (payloads) {
			for (auto &payload : *payloads) {
				WipeAndClear(payload);
			}
		}
	}
	for (const auto &[index, source] : duplicates) {
		result[index] = result[source];
		deadlines[index] = deadlines[source];
	}
	for (auto i = 0; i != int(result.size()); ++i) {
		if (ExpiredAt(deadlines[i], base::unixtime::now())) {
			WipeAndClear(result[i].text);
			result[i] = {};
		}
	}
	return result;
}

} // namespace SecretChats
