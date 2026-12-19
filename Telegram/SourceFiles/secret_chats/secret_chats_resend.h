#pragma once

#include "base/flat_set.h"
#include "secret_chats/secret_chats_store.h"
#include "secret_scheme.h"

#include <crl/crl.h>

namespace SecretChats::Resend {

inline constexpr auto kMaxRangeSize = 1000;

struct Range {
	int32 first = 0;
	int32 last = 0;
};

enum class Status {
	Serve,
	BadBounds,
	TooLarge,
	Throttled,
};

struct Request {
	Status status;
	Range range;
};

struct Retry {
	Range range;
	int delay = 0;
};

struct Slot {
	const OutboxOp *op = nullptr;
	bool skip = false;
};

[[nodiscard]] std::optional<Range> Missing(const ChatState &state, int32 seq);
[[nodiscard]] Range ToWire(const ChatState &state, Range range);
[[nodiscard]] Slot Select(
		const ChatState &state,
		int32 seq,
		const base::flat_set<uint64> &pendingFailures);
[[nodiscard]] bool IsPlaceholder(
		const SecretApi::MTPDecryptedMessage &message);
[[nodiscard]] std::optional<SecretApi::MTPDecryptedMessage> EarlyRequest(
		const PendingInbound &message);

class Scheduler final {
public:
	[[nodiscard]] Request check(
		const ChatState &state,
		Range wire,
		crl::time now);
	[[nodiscard]] bool defer(Range range);
	[[nodiscard]] std::optional<Retry> take(
		const ChatState &state,
		int32 first,
		int delay);

private:
	base::flat_map<int32, int32> _deferred;
	crl::time _windowStart = 0;
	int _served = 0;

};

} // namespace SecretChats::Resend
