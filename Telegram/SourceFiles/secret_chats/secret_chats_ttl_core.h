#pragma once

#include "secret_chats/secret_chats_lifetime.h"
#include "secret_chats/secret_chats_store.h"
#include "secret_chats/secret_chats_task.h"

#include <crl/crl.h>

namespace SecretChats::Ttl {

constexpr auto kReadPage = 256;
constexpr auto kContentReadPage = 1024;
constexpr auto kExpiredBatch = std::size_t{ 256 };
constexpr auto kExpiredFetch = 1024;

using Deadlines = std::vector<std::pair<int64, TimeId>>;

enum class Open {
	Allow,
	Deny,
	Start,
};

[[nodiscard]] Open OnOpen(
		const HistoryRecord &record,
		const Fn<void()> &load);
[[nodiscard]] std::optional<int32> Change(int32 ttl);
[[nodiscard]] int32 ForMessage(int32 ttl);
[[nodiscard]] bool Covered(const HistoryRecord &record);
[[nodiscard]] bool CanStart(const HistoryRecord &record);
[[nodiscard]] bool ContentReadTarget(const HistoryRecord &record, uint64 id);
[[nodiscard]] TimeId Deadline(const HistoryRecord &record, TimeId now);
[[nodiscard]] std::optional<TimeId> ReadDeadline(
		const HistoryRecord &record,
		TimeId readAt,
		bool outbound);

struct Receipt {
	TimeId maxDate = 0;
	TimeId readAt = 0;
	int64 through = 0;

	friend bool operator==(const Receipt &, const Receipt &) = default;
};

[[nodiscard]] bool DeferReceipt(
		std::vector<Receipt> &receipts,
		Receipt receipt);

class Scheduler final {
public:
	[[nodiscard]] bool canRetry(TimeId now) const;
	void resetRetry();
	void refused(TimeId now);
	[[nodiscard]] Task<std::optional<crl::time>> nextCheck(
		TimeId now,
		const std::vector<HistoryRecord> &history,
		const Fn<Task<std::optional<TimeId>>(TimeId)> &nextDeadline,
		const Fn<Task<bool>()> &expiredPageEmpty);
	[[nodiscard]] Task<std::vector<int>> expiredIndexes(
		TimeId now,
		const std::vector<HistoryRecord> &history,
		const Fn<Task<std::optional<Deadlines>>(TimeId, int64)> &fetch,
		const Fn<Task<int>(int64)> &ensureHead);

private:
	TimeId _retryAt = 0;
	int _delaySeconds = 0;
	TimeId _cursorDeadline = 0;
	int64 _cursorId = 0;

};

} // namespace SecretChats::Ttl
