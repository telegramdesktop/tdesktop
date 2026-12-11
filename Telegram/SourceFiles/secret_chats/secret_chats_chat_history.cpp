/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "secret_chats/secret_chats_chat_history.h"

#include "base/unixtime.h"
#include "main/main_session.h"
#include "secret_chats/secret_chats_chat.h"
#include "secret_chats/secret_chats_chat_search.h"
#include "secret_chats/secret_chats_encryption.h"
#include "secret_chats/secret_chats_instance.h"
#include "secret_chats/secret_chats_lifetime.h"
#include "secret_chats/secret_chats_media_tl.h"
#include "secret_chats/secret_chats_search_text.h"
#include "storage/details/storage_secret_chat_log.h"
#include "storage/storage_account.h"

namespace SecretChats {

Storage::details::SecretChatLogLocation HistoryPayloadLocation(
		const HistoryRecord &record) {
	return {
		.offset = record.payloadOffset,
		.seq = record.payloadSeq,
		.mac = record.payloadMac,
	};
}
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
			HistoryPayloadLocation(record),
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
			HistoryPayloadLocation(record),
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
	for (auto j = 0; j != int(indexes.size()); ++j) {
		auto &record = _history[indexes[j]];
		if (ExpiredAt(
				record.destroyAt,
				base::unixtime::now())) {
			WipeRecordPayload(record);
			continue;
		}
		ApplyHistoryPayload(
			record,
			(j < int(payloads.size())) ? payloads[j] : QByteArray());
	}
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
	const auto unfinished = queryHeads({
		.filter = HeadFilter::UnfinishedUpload,
		.first = _historyLoadFirst,
		.limit = kPageLimit,
	});
	if (!unfinished) {
		_historyLoading = false;
		return;
	}
	for (const auto &record : *unfinished) {
		if (record.sendFailed
			|| ranges::contains(
				_state.outbox,
				record.msgId,
				&OutboxOp::msgId)) {
			continue;
		}
		(void)cacheHead(record);
		dropSendingMedia(record.msgId);
	}
	if (int(unfinished->size()) < kPageLimit) {
		_historyLoading = false;
		return;
	}
	_historyLoadFirst = unfinished->back().msgId + 1;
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

QString Chat::recordText(MsgId msgId) {
	const auto cached = cachedHead(msgId.bare);
	if (cached && ExpiredAt(cached->destroyAt, base::unixtime::now())) {
		WipeRecordPayload(*cached);
		return {};
	} else if (cached && cached->payloadLoaded) {
		return cached->text;
	}
	auto record = cached
		? std::make_optional(*cached)
		: readHead(msgId.bare);
	if (!record) {
		return {};
	}
	const auto wipeRecord = gsl::finally([&] { WipeRecord(*record); });
	if (ExpiredAt(record->destroyAt, base::unixtime::now())) {
		return {};
	}
	auto payloads = _owner->loadHistoryPayloads(id(), {{
		record->msgId,
		{
			.offset = record->payloadOffset,
			.seq = record->payloadSeq,
			.mac = record->payloadMac,
		},
	}});
	if (!payloads) {
		LOG(("SecretChats Error: could not read payloads of chat %1."
			).arg(_state.rawId));
		return {};
	}
	const auto wipePayloads = gsl::finally([&] {
		for (auto &payload : *payloads) {
			WipeAndClear(payload);
		}
	});
	if (ExpiredAt(record->destroyAt, base::unixtime::now())) {
		return {};
	}
	ApplyHistoryPayload(
		*record,
		payloads->empty() ? QByteArray() : payloads->front());
	return ExpiredAt(record->destroyAt, base::unixtime::now())
		? QString()
		: std::move(record->text);
}

} // namespace SecretChats
