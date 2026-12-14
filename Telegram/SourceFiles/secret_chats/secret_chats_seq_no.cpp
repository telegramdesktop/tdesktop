#include "secret_chats/secret_chats_seq_no.h"

#include "secret_chats/secret_chats_encryption.h"
#include "secret_chats/secret_chats_store.h"

namespace SecretChats {

WireSeqNo TakeOutgoingSeqNo(ChatState &state) {
	const auto xIn = state.out ? 0 : 1;
	const auto result = WireSeqNo{
		.in = 2 * state.inSeqNo + xIn,
		.out = 2 * state.outSeqNo + (1 - xIn),
	};
	++state.outSeqNo;
	return result;
}

InboundSeqNo CheckInboundSeqNo(
		const ChatState &state,
		WireSeqNo wire,
		int version,
		bool resendPlaceholder) {
	using Status = SeqNoStatus;
	const auto xIn = state.out ? 0 : 1;
	if ((wire.in % 2) != (1 - xIn) || (wire.out % 2) != xIn) {
		return { Status::BadParity };
	} else if (wire.in < 0 || wire.out < 0) {
		return { Status::Negative };
	}
	const auto seq = wire.out / 2;
	if (seq < state.inSeqNo) {
		return { Status::Old, seq };
	}
	const auto placeholder = resendPlaceholder
		&& seq <= state.resendRequestedTill
		&& int64(wire.in) == int64(wire.out) + 1;
	const auto ack = placeholder ? state.hisInSeqNo : wire.in / 2;
	if (ack < state.hisInSeqNo) {
		return { Status::AckDecreased };
	} else if (ack > state.outSeqNo) {
		return { Status::AckTooHigh };
	} else if (version == 1
		&& state.mtprotoV2Watermark >= 0
		&& seq >= state.mtprotoV2Watermark) {
		return { Status::BelowVersion };
	}
	return { (seq > state.inSeqNo) ? Status::Gap : Status::Ready, seq, ack };
}

std::vector<uint64> ApplyInboundSeqNo(
		ChatState &state,
		const PendingInbound &message) {
	auto acknowledged = std::vector<uint64>();
	if (message.seq < 0) {
		return acknowledged;
	}
	++state.inSeqNo;
	state.hisInSeqNo = message.ack;
	if (message.version == 2 && state.mtprotoV2Watermark < 0) {
		state.mtprotoV2Watermark = message.seq;
	}
	std::erase_if(state.outbox, [&](OutboxOp &op) {
		if (!op.sent || op.seq >= message.ack) {
			return false;
		}
		acknowledged.push_back(op.randomId);
		WipeAndClear(op.wrapper);
		return true;
	});
	return acknowledged;
}

} // namespace SecretChats
