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
#include "secret_chats/secret_chats_encryption.h"
#include "secret_chats/secret_chats_instance.h"
#include "secret_chats/secret_chats_lifetime.h"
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

void Chat::ensurePayloadsAt(const std::vector<int> &indexes) {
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
		auto &record = _history[index];
		if (ExpiredAt(record.destroyAt, base::unixtime::now())) {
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
	}
	if (requests.empty()) {
		return;
	}
	auto payloads = _owner->loadHistoryPayloads(
		id(),
		requests);
	applyPayloads(wanted, payloads);
	for (auto &payload : payloads) {
		WipeAndClear(payload);
	}
}

void Chat::applyPayloads(
		const std::vector<int> &indexes,
		const std::vector<QByteArray> &payloads) {
	for (auto j = 0; j != int(indexes.size()); ++j) {
		auto &record = _history[indexes[j]];
		if (ExpiredAt(record.destroyAt, base::unixtime::now())) {
			WipeRecordPayload(record);
			continue;
		}
		record.payloadLoaded = true;
		if (j >= int(payloads.size()) || payloads[j].isEmpty()) {
			LOG(
				("SecretChats Error: payload of record %1 is "
					"no longer "
				"readable.").arg(record.msgId));
			record.payloadUnreadable = true;
			continue;
		}
		if (record.payloadSealed) {
			if (!ApplyPayload(record, payloads[j])) {
				LOG(
					("SecretChats Error: could not parse "
						"the payload of "
					"record %1.").arg(record.msgId));
				record.payloadUnreadable = true;
			} else {
				record.payloadUnreadable = false;
			}
		} else {
			auto legacy = DeserializeRecord(payloads[j]);
			if (!legacy) {
				LOG(
					("SecretChats Error: could not parse "
						"legacy record %1."
					).arg(record.msgId));
				record.payloadUnreadable = true;
				continue;
			}
			record.text = std::move(legacy->text);
			record.entitiesTl = std::move(legacy->entitiesTl);
			record.mediaTl = std::move(legacy->mediaTl);
			record.file = legacy->file;
			record.viaBotName = std::move(legacy->viaBotName);
			record.payloadUnreadable = false;
		}
		RefreshMediaFlags(record);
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
	record.file = {};
	record.payloadLoaded = false;
}

void Chat::unloadPayloads() {
	for (auto i = 0; i != int(_history.size()); ++i) {
		unloadPayloadAt(i);
	}
}

void Chat::unloadPayloadOutside(int from, int till) {
	for (auto i = 0; i != int(_history.size()); ++i) {
		if (i < from || i > till) {
			unloadPayloadAt(i);
		}
	}
}

bool Chat::writeHead(const HistoryRecord &record) {
	return _owner->writeHead(
		id(),
		record.msgId,
		SerializeHead(record));
}

void Chat::writeRecord(HistoryRecord &record, bool updatePayload) {
	if (updatePayload) {
		auto plain = SerializePayload(record);
		const auto location = _owner->writeHistoryPayload(
			id(),
			record.msgId,
			plain,
			true);
		WipeAndClear(plain);
		if (!location) {
			LOG(
				("SecretChats Error: could not write the "
					"payload of "
				"record %1.").arg(record.msgId));
			return;
		}
		record.payloadOffset = location->offset;
		record.payloadSeq = location->seq;
		record.payloadMac = location->mac;
		record.payloadSealed = true;
		record.payloadLoaded = true;
		RefreshMediaFlags(record);
		invalidateSearchCache();
		writeSearchSlot(record);
	}
	(void)writeHead(record);
}

void Chat::removeRecordStorage(int64 msgId) {
	if (!_owner->removeHistoryRecords(id(), { msgId })) {
		LOG(("SecretChats Error: could not remove record %1 of chat "
			"%2."
			).arg(msgId).arg(_state.rawId));
	}
}

void Chat::compactPayloadLog() {
	auto entries = _owner->compactHistory(id());
	if (entries.empty()) {
		return;
	}
	auto locations
		= base::flat_map<
			int64,
			Storage::details::SecretChatLogLocation>();
	for (const auto &entry : entries) {
		locations[entry.key] = entry.location;
	}
	auto changed = false;
	auto missing = std::vector<int64>();
	for (auto &record : _history) {
		const auto i = locations.find(record.msgId);
		if (i == end(locations)) {
			missing.push_back(record.msgId);
			continue;
		}
		if (record.payloadOffset != i->second.offset
			|| record.payloadSeq != i->second.seq
			|| record.payloadMac != i->second.mac) {
			record.payloadOffset = i->second.offset;
			record.payloadSeq = i->second.seq;
			record.payloadMac = i->second.mac;
			changed = true;
		}
	}
	if (!missing.empty()) {
		auto kept = std::vector<HistoryRecord>();
		kept.reserve(_history.size() - missing.size());
		auto drop = base::flat_set<int64>(
			missing.begin(),
			missing.end());
		for (auto &record : _history) {
			if (drop.contains(record.msgId)) {
				removeRecordStorage(record.msgId);
				dropSearchSlot(record.msgId);
			} else {
				kept.push_back(std::move(record));
			}
		}
		_history = std::move(kept);
		invalidateSearchCache();
		changed = true;
	}
	if (!changed) {
		return;
	}
	auto heads = std::vector<QByteArray>();
	heads.reserve(_history.size());
	for (const auto &record : _history) {
		heads.push_back(SerializeHead(record));
	}
	_owner->replaceHeads(id(), heads);
}

void Chat::normalizeUnread() {
	if (!_history.empty() && !_state.inboxReadKnown) {
		auto till = int64(0);
		for (const auto &record : _history) {
			if (!record.out
				&& !record.ttlChange
				&& !record.screenshot
				&& !record.unread) {
				till = std::max(till, record.msgId);
			}
		}
		_state.inboxReadTillId = till;
		_state.inboxReadKnown = true;
		persist();
	}
	updateUnreadFlags();
}

void Chat::updateUnreadFlags() {
	for (auto &record : _history) {
		record.unread = !record.out
			&& !record.ttlChange
			&& !record.screenshot
			&& (record.msgId > _state.inboxReadTillId);
	}
}

void Chat::loadHistoryRecords(
		const Storage::DeletionHistoryRelocations &relocations) {
	const auto heads = _owner->loadHeads(id());
	auto needMigration = heads.empty();
	if (!heads.empty()) {
		_history.reserve(heads.size());
		for (const auto &head : heads) {
			if (auto record = DeserializeHead(head)) {
				_history.push_back(std::move(*record));
			}
		}
		if (int(_history.size()) != int(heads.size())) {
			LOG(
				("SecretChats Warning: only %1 of %2 heads "
					"parsed, "
				"rebuilding from the payload log.").arg(
					int(_history.size())
				).arg(int(heads.size())));
			_history.clear();
			needMigration = true;
		}
	}
	if (needMigration) {
		auto entries = _owner->loadHistoryEntries(id());
		_history.reserve(entries.size());
		for (const auto &entry : entries) {
			auto record = HistoryRecord();
			if (entry.sealed) {
				record.msgId = entry.msgId;
				if (!ApplyPayload(record, entry.payload)) {
					continue;
				}
				record.payloadSealed = true;
			} else {
				auto legacy = DeserializeRecord(
					entry.payload);
				if (!legacy) {
					continue;
				}
				record = std::move(*legacy);
				record.payloadSealed = false;
				record.payloadLoaded = true;
			}
			record.payloadOffset = entry.location.offset;
			record.payloadSeq = entry.location.seq;
			record.payloadMac = entry.location.mac;
			RefreshMediaFlags(record);
			_history.push_back(std::move(record));
		}
		for (auto &entry : entries) {
			WipeAndClear(entry.payload);
		}
		if (!_history.empty()) {
			auto written = std::vector<QByteArray>();
			written.reserve(_history.size());
			for (const auto &record : _history) {
				written.push_back(SerializeHead(record));
			}
			_owner->replaceHeads(id(), written);
			unloadPayloads();
		}
	}
	if (_history.empty()) {
		return;
	}
	applyDeletionRelocations(relocations);
	if (session().local().secretChatDeletions(id()).empty()) {
		compactPayloadLog();
	}
	if (_history.size() > 2) {
		auto probes = std::vector<std::pair<
			int64,
			Storage::details::SecretChatLogLocation>>();
		const auto probeAt = [&](int index) {
			const auto &record = _history[index];
			probes.push_back({
				record.msgId,
				HistoryPayloadLocation(record),
			});
		};
		probeAt(0);
		probeAt(int(_history.size()) / 2);
		probeAt(int(_history.size()) - 1);
		auto payloads = _owner->loadHistoryPayloads(
			id(),
			probes);
		auto readable = false;
		for (auto &payload : payloads) {
			readable = readable || !payload.isEmpty();
			WipeAndClear(payload);
		}
		if (!readable && _owner->historyUnavailable(id())) {
			LOG(("SecretChats Error: payload log of chat %1 is "
				"unavailable, "
				"keeping %2 heads quarantined.").arg(
					_state.rawId
				).arg(_history.size()));
		} else if (!readable) {
			LOG(
				("SecretChats Error: payload log of chat %1 "
					"is gone, "
				"clearing %2 heads.").arg(
					_state.rawId
				).arg(_history.size()));
			if (!_owner->clearHistory(id())) {
				LOG(("SecretChats Error: could not clear the "
					"heads of "
					"chat %1.").arg(_state.rawId));
				return;
			}
			_history.clear();
			return;
		}
	}
	normalizeUnread();
	auto dropped = std::vector<int>();
	for (auto i = 0; i != int(_history.size()); ++i) {
		const auto &record = _history[i];
		if (record.out
			&& !record.ttlChange
			&& record.fileMissing) {
			dropped.push_back(i);
		}
	}
	for (auto i = dropped.rbegin(); i != dropped.rend(); ++i) {
		const auto index = *i;
		ensurePayloadAt(index);
		const auto msgId = _history[index].msgId;
		const auto randomId = _history[index].randomId;
		_randomIdToMsgId.remove(randomId);
		scrubRecordMedia(_history[index]);
		WipeRecord(_history[index]);
		eraseRecordAt(index);
		removeRecordStorage(msgId);
	}
	if (!dropped.empty()) {
		_windowLo = _windowHi = -1;
	}
	indexRandomIds();
	applyHistoryCounts();
}

void Chat::loadAllPayloadsForTest() {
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
}

QString Chat::recordText(MsgId msgId) {
	const auto i = ranges::find(
		_history,
		msgId.bare,
		&HistoryRecord::msgId);
	if (i == end(_history)) {
		return {};
	} else if (ExpiredAt(i->destroyAt, base::unixtime::now())) {
		WipeRecordPayload(*i);
		return {};
	}
	ensurePayloadAt(int(i - begin(_history)));
	return ExpiredAt(
		i->destroyAt,
		base::unixtime::now()) ? QString() : i->text;
}

} // namespace SecretChats
