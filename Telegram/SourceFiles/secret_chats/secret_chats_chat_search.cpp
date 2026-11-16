/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "secret_chats/secret_chats_chat_search.h"

#include "base/unixtime.h"
#include "main/main_session.h"
#include "secret_chats/secret_chats_chat.h"
#include "secret_chats/secret_chats_instance.h"
#include "secret_chats/secret_chats_lifetime.h"
#include "secret_chats/secret_chats_search.h"
#include "storage/storage_account.h"

#include <bit>

namespace SecretChats {
namespace {

[[nodiscard]] bool Searchable(const HistoryRecord &record, TimeId now) {
	return !record.ttlChange
		&& !record.screenshot
		&& !ExpiredAt(record.destroyAt, now);
}

[[nodiscard]] const HistoryRecord *FindRecord(
		const std::vector<HistoryRecord> &records,
		int64 msgId) {
	const auto i = ranges::lower_bound(
		records,
		msgId,
		ranges::less(),
		&HistoryRecord::msgId);
	return (i != end(records) && i->msgId == msgId)
		? &*i
		: nullptr;
}

} // namespace

void Chat::ensureSearchSlots() {
	if (_searchSlotsLoaded) {
		return;
	}
	startSearchLoad();
}

void Chat::startSearchLoad() {
	_searchSlotsLoaded = true;
	_searchLoadDone = false;
	_searchPendingIndex = 0;
	_searchLoadStats = SearchLoadStats();
	auto stats = Instance::SearchLoadStats();
	_searchPending = _owner->readSearchEntries(id(), &stats);
	_searchLoadStats.keys = stats.keys;
	_searchLoadStats.replay = stats.replay;
	_searchLoadStats.entries = stats.entries;
	_searchLoadStats.frames = stats.frames;
	_searchLoadStats.records = stats.records;
	const auto started = crl::now();
	std::sort(
		_searchPending.begin(),
		_searchPending.end(),
		[](const auto &a, const auto &b) { return a.key < b.key; });
	_searchLoadStats.sort = crl::now() - started;
	_searchSlots.reserve(_searchPending.size());
	_searchLoadTimer.callOnce(0);
}

crl::time Chat::searchLoadTotal() const {
	return _searchLoadStats.keys
		+ _searchLoadStats.replay
		+ _searchLoadStats.sort
		+ _searchLoadStats.open
		+ _searchLoadStats.deserialize;
}

void Chat::processSearchLoadChunk() {
	if (!_searchSlotsLoaded || _searchLoadDone) {
		return;
	}
	constexpr auto kOpenChunk = 512;
	auto opened = std::vector<Instance::SearchSlot>();
	const auto openStarted = crl::now();
	const auto consumed = _owner->openSearchSlots(
		id(),
		_searchPending,
		_searchPendingIndex,
		kOpenChunk,
		&opened);
	_searchPendingIndex += consumed;
	_searchLoadStats.open += crl::now() - openStarted;
	const auto deserializeStarted = crl::now();
	const auto loaded = int(_searchSlots.size());
	for (auto &entry : opened) {
		auto slot = Search::DeserializeSlot(entry.slot);
		WipeAndClear(entry.slot);
		if (!slot) {
			continue;
		}
		_searchSlots.push_back({ entry.msgId, std::move(*slot) });
		++_searchLoadStats.opened;
	}
	_searchLoadStats.deserialize += crl::now() - deserializeStarted;
	if (int(_searchSlots.size()) != loaded) {
		const auto split = int(ranges::lower_bound(
			begin(_searchSlots),
			begin(_searchSlots) + loaded,
			_searchSlots[loaded].msgId,
			ranges::less(),
			&SearchSlotEntry::msgId)
			- begin(_searchSlots));
		std::inplace_merge(
			begin(_searchSlots) + split,
			begin(_searchSlots) + loaded,
			end(_searchSlots),
			[](const auto &a, const auto &b) {
				return a.msgId < b.msgId;
			});
		const auto unique = std::unique(
			begin(_searchSlots) + split,
			end(_searchSlots),
			[](const auto &a, const auto &b) {
				return a.msgId == b.msgId;
			});
		for (auto i = unique; i != end(_searchSlots); ++i) {
			Search::WipeSlot(i->slot);
		}
		_searchSlots.erase(unique, end(_searchSlots));
	}
	if (_searchPendingIndex >= int(_searchPending.size())) {
		finishSearchLoad();
	} else {
		_searchLoadTimer.callOnce(0);
	}
}

void Chat::finishSearchLoad() {
	_searchLoadDone = true;
	_searchPending.clear();
	_searchPending.shrink_to_fit();
	scheduleSearchBackfill();
	if (_owner->packSearchLog(id())) {
		LOG(
			("SecretChats Info: repacked the search sidecar of "
				"chat %1."
			).arg(_state.rawId));
	}
}

void Chat::clearSearchLoad() {
	_searchLoadTimer.cancel();
	_searchPending.clear();
	_searchPending.shrink_to_fit();
	_searchPendingIndex = 0;
	_searchLoadDone = false;
	_searchLoadStats = SearchLoadStats();
}

void Chat::scheduleSearchBackfill() {
	if (_searchBackfillDone) {
		return;
	}
	if (_searchBackfillIndex < 0) {
		_searchBackfillIndex = int(_history.size()) - 1;
	}
	if (_searchBackfillIndex < 0) {
		_searchBackfillDone = true;
		return;
	}
	_searchBackfillTimer.callOnce(0);
}

void Chat::backfillSearchSlotsChunk() {
	if (!_searchSlotsLoaded || !_searchLoadDone) {
		return;
	}
	_searchBackfillIndex = std::min(
		_searchBackfillIndex,
		int(_history.size()) - 1);
	constexpr auto kChunk = 64;
	constexpr auto kIterations = 4096;
	auto pending = std::vector<Instance::SearchSlot>();
	auto built = std::vector<Search::Slot>();
	auto processed = 0;
	auto iterations = 0;
	while (_searchBackfillIndex >= 0
		&& processed != kChunk
		&& iterations != kIterations) {
		++iterations;
		const auto index = _searchBackfillIndex--;
		const auto &record = _history[index];
		if (!record.payloadSealed
			|| record.payloadUnreadable
			|| !searchSlotMissing(record.msgId)) {
			continue;
		}
		const auto wasLoaded = record.payloadLoaded;
		ensurePayloadAt(index);
		const auto &loaded = _history[index];
		if (loaded.payloadUnreadable) {
			continue;
		}
		built.push_back(
			Search::BuildSlot(
			loaded.text,
			loaded.hasMedia));
		pending.push_back({
			.msgId = loaded.msgId,
			.slot = Search::SerializeSlot(built.back()),
		});
		++processed;
		if (!wasLoaded
			&& !(index >= _windowLo && index <= _windowHi)) {
			unloadPayloadAt(index);
		}
	}
	if (!pending.empty()) {
		const auto written = _owner->writeSearchSlots(
			id(),
			pending);
		for (auto i = 0; i != int(pending.size()); ++i) {
			if (written[i]) {
				updateSearchSlot(pending[i].msgId, built[i]);
			} else {
				dropSearchSlot(pending[i].msgId);
			}
		}
	}
	if (_searchBackfillIndex >= 0) {
		_searchBackfillTimer.callOnce(4);
	} else {
		_searchBackfillDone = true;
	}
}

const Search::Slot *Chat::findSearchSlot(int64 msgId) const {
	const auto i = ranges::lower_bound(
		_searchSlots,
		msgId,
		ranges::less(),
		&SearchSlotEntry::msgId);
	return (i != end(_searchSlots) && i->msgId == msgId)
		? &i->slot
		: nullptr;
}

bool Chat::searchSlotMissing(int64 msgId) const {
	return !findSearchSlot(msgId);
}

void Chat::writeSearchSlot(const HistoryRecord &record) {
	if (record.payloadUnreadable) {
		dropSearchSlot(record.msgId);
		return;
	}
	const auto slot = Search::BuildSlot(record.text, record.hasMedia);
	if (!_owner->writeSearchSlot(
			id(),
			record.msgId,
			Search::SerializeSlot(slot))) {
		dropSearchSlot(record.msgId);
		return;
	}
	updateSearchSlot(record.msgId, slot);
}

void Chat::updateSearchSlot(int64 msgId, const Search::Slot &slot) {
	if (!_searchSlotsLoaded) {
		return;
	}
	const auto i = ranges::lower_bound(
		_searchSlots,
		msgId,
		ranges::less(),
		&SearchSlotEntry::msgId);
	if (i != end(_searchSlots) && i->msgId == msgId) {
		i->slot = slot;
	} else {
		_searchSlots.insert(i, { msgId, slot });
	}
}

void Chat::dropSearchSlot(int64 msgId) {
	if (!_searchSlotsLoaded) {
		return;
	}
	const auto i = ranges::lower_bound(
		_searchSlots,
		msgId,
		ranges::less(),
		&SearchSlotEntry::msgId);
	if (i != end(_searchSlots) && i->msgId == msgId) {
		Search::WipeSlot(i->slot);
		_searchSlots.erase(i);
	}
}

void Chat::clearSearchSlotsLocal() {
	wipeSearchSlots();
	invalidateSearchCache();
}

void Chat::wipeSearchSlots() {
	for (auto &entry : _searchSlots) {
		Search::WipeSlot(entry.slot);
	}
	_searchSlots.clear();
	_searchSlots.shrink_to_fit();
	_searchSlotsLoaded = false;
	clearSearchLoad();
	_searchBackfillIndex = -1;
	_searchBackfillDone = false;
	_searchBackfillTimer.cancel();
	invalidateSearchCache();
}

int Chat::searchUnindexedCount() const {
	auto result = 0;
	for (const auto &record : _history) {
		if (record.ttlChange || record.screenshot) {
			continue;
		}
		if (searchSlotMissing(record.msgId)) {
			++result;
		}
	}
	return result;
}

QString Chat::searchSlotInfo(MsgId msgId) const {
	const auto slot = findSearchSlot(msgId.bare);
	if (!slot) {
		return u"missing"_q;
	}
	auto bits = 0;
	for (const auto word : slot->bloom) {
		bits += std::popcount(word);
	}
	return u"v=%1 flags=%2 unique=%3 bits=%4 overflow=%5 empty=%6"_q
		.arg(Search::kSlotVersion)
		.arg(int(slot->flags))
		.arg(int(slot->unique))
		.arg(bits)
		.arg(slot->overflow() ? 1 : 0)
		.arg(slot->empty() ? 1 : 0);
}

void Chat::buildSearchCache(
		const QString &trimmed,
		const QString &folded) {
	const auto started = crl::now();
	const auto loadsBefore = _owner->historyEntriesLoads();
	auto stats = SearchStats();
	auto &cache = _searchCache;
	cache.folded = folded;
	cache.matches.clear();
	const auto useFilter = int(folded.size())
		>= Search::kShortQueryLimit;
	const auto now = base::unixtime::now();
	auto candidates = std::vector<int>();
	for (auto i = 0; i != int(_history.size()); ++i) {
		const auto &record = _history[i];
		if (!Searchable(record, now)) {
			continue;
		}
		++stats.slots;
		const auto slot = findSearchSlot(record.msgId);
		if (slot) {
			if (slot->empty()) {
				continue;
			}
			if (useFilter
				&& !Search::SlotMayMatch(
				*slot,
				folded)) {
				continue;
			}
		} else {
			if (record.payloadUnreadable) {
				continue;
			}
			++stats.unindexed;
		}
		++stats.candidates;
		candidates.push_back(i);
	}
	constexpr auto kBatch = 256;
	for (auto start = 0; start < int(
		candidates.size()); start += kBatch) {
		const auto till = std::min(
			start + kBatch,
			int(candidates.size()));
		auto indexes = std::vector<int>(
			candidates.begin() + start,
			candidates.begin() + till);
		auto wasLoaded = std::vector<char>(indexes.size(), 0);
		for (auto j = 0; j != int(indexes.size()); ++j) {
			wasLoaded[j]
				= _history[indexes[j]].payloadLoaded ? 1 : 0;
		}
		ensurePayloadsAt(indexes);
		for (auto j = 0; j != int(indexes.size()); ++j) {
			const auto index = indexes[j];
			const auto &record = _history[index];
			++stats.verified;
			if (!wasLoaded[j]) {
				++stats.payloadReads;
			}
			if (!record.payloadUnreadable
				&& Search::Matches(record.text, trimmed)) {
				cache.matches.push_back(record.msgId);
			}
		}
		for (auto j = 0; j != int(indexes.size()); ++j) {
			const auto index = indexes[j];
			if (!wasLoaded[j]
				&& !(index >= _windowLo
					&& index <= _windowHi)) {
				unloadPayloadAt(index);
			}
		}
	}
	std::sort(
		cache.matches.begin(),
		cache.matches.end(),
		std::greater<>());
	cache.valid = true;
	stats.fullLoads = _owner->historyEntriesLoads() - loadsBefore;
	stats.elapsed = crl::now() - started;
	_lastSearchStats = stats;
}

Chat::SearchResult Chat::searchLocal(
		const QString &query,
		MsgId below,
		int limit) {
	const auto started = crl::now();
	auto result = SearchResult();
	const auto trimmed = query.trimmed();
	if (trimmed.isEmpty() || limit <= 0) {
		return result;
	}
	ensureSearchSlots();
	const auto folded = Search::Fold(trimmed);
	if (!_searchCache.valid || _searchCache.folded != folded) {
		buildSearchCache(trimmed, folded);
	}
	const auto now = base::unixtime::now();
	auto total = 0;
	for (const auto msgId : _searchCache.matches) {
		const auto record = FindRecord(_history, msgId);
		if (!record || !Searchable(*record, now)) {
			continue;
		}
		++total;
		if (below && (MsgId(msgId) >= below)) {
			continue;
		}
		if (int(result.ids.size()) < limit) {
			result.ids.push_back(msgId);
		}
	}
	result.total = total;
	_lastSearchStats.elapsed = crl::now() - started;
	return result;
}

void Chat::invalidateSearchCache() {
	_searchCache.valid = false;
	_searchCache.folded.clear();
	_searchCache.matches.clear();
}

} // namespace SecretChats
