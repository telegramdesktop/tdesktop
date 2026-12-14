#pragma once

#include "base/basic_types.h"

#include <vector>

namespace SecretChats {

struct ChatState;
struct PendingInbound;

struct WireSeqNo {
	int in = 0;
	int out = 0;
};

enum class SeqNoStatus {
	Ready,
	Gap,
	Old,
	BadParity,
	Negative,
	AckDecreased,
	AckTooHigh,
	BelowVersion,
};

struct InboundSeqNo {
	SeqNoStatus status;
	int seq = 0;
	int ack = 0;
};

[[nodiscard]] WireSeqNo TakeOutgoingSeqNo(ChatState &state);
[[nodiscard]] InboundSeqNo CheckInboundSeqNo(
		const ChatState &state,
		WireSeqNo wire,
		int version,
		bool resendPlaceholder);
[[nodiscard]] std::vector<uint64> ApplyInboundSeqNo(
		ChatState &state,
		const PendingInbound &message);

} // namespace SecretChats
