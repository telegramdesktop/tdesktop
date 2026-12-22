#include "secret_chats/secret_chats_ttl_core.h"

#include "secret_chats/secret_chats_media_tl.h"

#include <limits>

namespace SecretChats::Ttl {
namespace {

constexpr auto kPeerReportsOpenMaxTtl = 60;
constexpr auto kMinCheckDelay = crl::time(1000);
constexpr auto kMaxCheckDelay = crl::time(24 * 60 * 60 * 1000);
constexpr auto kMaxRetrySeconds = 30;

} // namespace

Open OnOpen(const HistoryRecord &record, const Fn<void()> &load) {
	if (record.out || !CanStart(record)) {
		return Open::Allow;
	}
	load();
	if (!record.payloadLoaded || record.payloadUnreadable) {
		return Open::Deny;
	}
	return record.mediaTl.isEmpty() ? Open::Allow : Open::Start;
}

std::optional<int32> Change(int32 ttl) {
	if (ttl < 0) {
		return std::nullopt;
	}
	return ForMessage(ttl);
}

int32 ForMessage(int32 ttl) {
	return std::clamp(ttl, 0, kMaxTtl);
}

bool Covered(const HistoryRecord &record) {
	return record.ttl > 0
		&& !record.mediaTl.isEmpty()
		&& CoveredMedia(record.mediaTl, record.ttl);
}

bool CanStart(const HistoryRecord &record) {
	return record.ttl > 0 && !record.destroyAt;
}

bool ContentReadTarget(const HistoryRecord &record, uint64 id) {
	return record.randomId == id
		&& record.out
		&& !record.ttlChange
		&& !record.screenshot;
}

TimeId Deadline(const HistoryRecord &record, TimeId now) {
	const auto sum = int64(now) + int64(record.ttl);
	const auto limit = int64(std::numeric_limits<TimeId>::max());
	return TimeId(std::min(sum, limit));
}

std::optional<TimeId> ReadDeadline(
		const HistoryRecord &record,
		TimeId readAt,
		bool outbound) {
	const auto waitsForOpen = (!outbound
			|| record.ttl <= kPeerReportsOpenMaxTtl)
		&& record.ttl > 0
		&& !record.mediaTl.isEmpty()
		&& CountdownOnOpen(record.mediaTl, record.ttl);
	if (!record.payloadUnreadable && waitsForOpen) {
		return std::nullopt;
	}
	return Deadline(record, readAt);
}

bool DeferReceipt(std::vector<Receipt> &receipts, Receipt receipt) {
	const auto covers = [](const Receipt &a, const Receipt &b) {
		return a.maxDate >= b.maxDate
			&& a.through >= b.through
			&& a.readAt <= b.readAt;
	};
	const auto schedule = receipts.empty();
	if (ranges::any_of(receipts, [&](const Receipt &item) {
			return covers(item, receipt);
		})) {
		return false;
	}
	std::erase_if(receipts, [&](const Receipt &item) {
		return covers(receipt, item);
	});
	const auto i = ranges::upper_bound(
		receipts,
		receipt.readAt,
		ranges::less(),
		&Receipt::readAt);
	receipts.insert(i, receipt);
	return schedule;
}

bool Scheduler::canRetry(TimeId now) const {
	return now >= _retryAt;
}

void Scheduler::resetRetry() {
	_retryAt = 0;
	_delaySeconds = 0;
}

void Scheduler::refused(TimeId now) {
	_delaySeconds = _delaySeconds
		? std::min(_delaySeconds * 2, kMaxRetrySeconds)
		: 1;
	_retryAt = now + _delaySeconds;
}

Task<std::optional<crl::time>> Scheduler::nextCheck(
		TimeId now,
		const std::vector<HistoryRecord> &history,
		const Fn<Task<std::optional<TimeId>>(TimeId)> &nextDeadline,
		const Fn<Task<bool>()> &expiredPageEmpty) {
	auto nearest = co_await nextDeadline(0);
	if (nearest && ExpiredAt(*nearest, now)) {
		if (co_await expiredPageEmpty()) {
			nearest = co_await nextDeadline(now);
		}
	}
	if (!nearest) {
		nearest = TimeId(0);
		for (const auto &record : history) {
			if (record.destroyAt > 0
				&& (!*nearest || record.destroyAt < *nearest)) {
				nearest = record.destroyAt;
			}
		}
	}
	if (!*nearest) {
		resetRetry();
		co_return std::nullopt;
	}
	const auto left = (crl::time(*nearest) - crl::time(now)) * 1000;
	auto delay = std::clamp(left, kMinCheckDelay, kMaxCheckDelay);
	if (!canRetry(now) && ExpiredAt(*nearest, now)) {
		delay = std::max(delay, crl::time(_retryAt - now) * 1000);
	} else {
		_retryAt = 0;
	}
	co_return delay;
}

Task<std::vector<int>> Scheduler::expiredIndexes(
		TimeId now,
		const std::vector<HistoryRecord> &history,
		const Fn<Task<std::optional<Deadlines>>(TimeId, int64)> &fetch,
		const Fn<Task<int>(int64)> &ensureHead) {
	auto result = std::vector<int>();
	auto expired = std::vector<int64>();
	const auto ids = co_await fetch(_cursorDeadline, _cursorId);
	if (ids) {
		expired.reserve(std::min(ids->size(), kExpiredBatch));
		for (const auto [msgId, deadline] : *ids) {
			_cursorDeadline = deadline;
			_cursorId = msgId;
			const auto index = co_await ensureHead(msgId);
			if (index >= 0
				&& history[index].msgId == msgId
				&& ExpiredAt(history[index].destroyAt, now)) {
				expired.push_back(msgId);
				if (expired.size() == kExpiredBatch) {
					break;
				}
			}
		}
		if (ids->empty()
			|| (ids->size() < std::size_t(kExpiredFetch)
				&& expired.size() < kExpiredBatch)) {
			_cursorDeadline = 0;
			_cursorId = 0;
		}
		result.reserve(expired.size());
		for (const auto msgId : expired) {
			const auto index = co_await ensureHead(msgId);
			if (index >= 0) {
				result.push_back(index);
			}
		}
		std::sort(begin(result), end(result));
	} else {
		_cursorDeadline = 0;
		_cursorId = 0;
		for (auto i = 0; i != int(history.size()); ++i) {
			if (ExpiredAt(history[i].destroyAt, now)) {
				result.push_back(i);
				if (result.size() == kExpiredBatch) {
					break;
				}
			}
		}
	}
	co_return result;
}

} // namespace SecretChats::Ttl
