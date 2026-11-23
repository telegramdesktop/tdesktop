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
#include "secret_chats/secret_chats_search.h"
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

[[nodiscard]] bool SearchInjectPoint(const char *point) {
	const auto value = qEnvironmentVariable("TDESKTOP_SEARCH_INJECT");
	return value == QLatin1String(point);
}

} // namespace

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

void Chat::ensureExpiredMediaPayloads() {
	const auto now = base::unixtime::now();
	auto indexes = std::vector<int>();
	for (auto i = 0; i != int(_history.size()); ++i) {
		const auto &record = _history[i];
		if (ExpiredAt(record.destroyAt, now)
			&& record.hasMedia
			&& !record.payloadLoaded) {
			indexes.push_back(i);
		}
	}
	ensurePayloadsAt(indexes, true);
}

void Chat::ensurePayloadsAt(
		const std::vector<int> &indexes,
		bool includeExpired) {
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
		if (!includeExpired
			&& ExpiredAt(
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
	}
	if (requests.empty()) {
		return;
	}
	auto payloads = _owner->loadHistoryPayloads(
		id(),
		requests);
	applyPayloads(wanted, payloads, includeExpired);
	for (auto &payload : payloads) {
		WipeAndClear(payload);
	}
}

void Chat::applyPayloads(
		const std::vector<int> &indexes,
		const std::vector<QByteArray> &payloads,
		bool includeExpired) {
	for (auto j = 0; j != int(indexes.size()); ++j) {
		auto &record = _history[indexes[j]];
		if (!includeExpired
			&& ExpiredAt(
				record.destroyAt,
				base::unixtime::now())) {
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

bool Chat::writeRecord(HistoryRecord &record, bool update) {
	if (record.payloadUnreadable) {
		return false;
	}
	RefreshMediaFlags(record);
	auto slot = Search::BuildSlot(record.text, record.hasMedia);
	auto slotBytes = Search::SerializeSlot(slot);
	auto plain = SerializePayload(record);
	const auto wipe = gsl::finally([&] {
		WipeAndClear(plain);
		WipeAndClear(slotBytes);
		Search::WipeSlot(slot);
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
			|| !_owner->writeSearchSlot(
				id(),
				record.msgId,
				slotBytes)
			|| SearchInjectPoint("slot-head")) {
			return false;
		}
		auto head = record;
		head.payloadLoaded = true;
		head.payloadSealed = true;
		head.payloadOffset = location->offset;
		head.payloadSeq = location->seq;
		head.payloadMac = location->mac;
		return writeHead(head);
	});
	if (saved) {
		record.payloadLoaded = true;
		record.payloadSealed = true;
		record.payloadOffset = location->offset;
		record.payloadSeq = location->seq;
		record.payloadMac = std::move(location->mac);
		invalidateSearchCache();
		updateSearchSlot(record.msgId, slot);
	}
	return saved;
}

void Chat::removeRecordStorage(int64 msgId) {
	if (!_owner->removeHistoryRecords(id(), { msgId })) {
		LOG(("SecretChats Error: could not remove record %1 of chat "
			"%2."
			).arg(msgId).arg(_state.rawId));
	}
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

void Chat::loadHistoryRecords() {
	const auto heads = _owner->loadHeads(id());
	_history.reserve(heads.size());
	for (const auto &head : heads) {
		auto record = DeserializeHead(head);
		if (!record) {
			LOG((
				"SecretChats Error: invalid stored history "
				"head for chat %1.")
				.arg(_state.rawId));
			_history.clear();
			return;
		}
		_history.push_back(std::move(*record));
	}
	if (_history.empty()) {
		return;
	}
	normalizeUnread();
	auto dropped = std::vector<int>();
	for (auto i = 0; i != int(_history.size()); ++i) {
		const auto &record = _history[i];
		if (record.out
			&& !record.ttlChange
			&& record.fileMissing
			&& !ranges::contains(
				_state.outbox,
				record.msgId,
				&OutboxOp::msgId)) {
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
