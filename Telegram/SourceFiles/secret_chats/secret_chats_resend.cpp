#include "secret_chats/secret_chats_resend.h"

#include "secret_chats/secret_chats_tl_view.h"

namespace SecretChats::Resend {
namespace {

constexpr auto kWindow = crl::time(60 * 1000);
constexpr auto kServedPerWindow = 4096;
constexpr auto kMaxRetryDelay = 30;

} // namespace

std::optional<Range> Missing(const ChatState &state, int32 seq) {
	if (seq <= state.inSeqNo || seq - 1 <= state.resendRequestedTill) {
		return std::nullopt;
	}
	auto first = std::max(state.inSeqNo, state.resendRequestedTill + 1);
	while (first > state.inSeqNo
		&& first < seq
		&& state.pendingInbound.contains(first)) {
		++first;
	}
	if (first == seq) {
		return std::nullopt;
	}
	return Range{ first, seq - 1 };
}

Range ToWire(const ChatState &state, Range range) {
	const auto parity = state.out ? 0 : 1;
	return { 2 * range.first + parity, 2 * range.last + parity };
}

Slot Select(
		const ChatState &state,
		int32 seq,
		const base::flat_set<uint64> &pendingFailures) {
	const auto i = ranges::find(state.outbox, seq, &OutboxOp::seq);
	if (i == end(state.outbox)) {
		return {};
	}
	return { &*i, !i->service && pendingFailures.contains(i->randomId) };
}

bool IsPlaceholder(const SecretApi::MTPDecryptedMessage &message) {
	using namespace SecretApi;
	if (message.type() != mtpc_decryptedMessageService) {
		return false;
	}
	const auto &service = message.c_decryptedMessageService();
	const auto &action = service.vaction();
	if (action.type() != mtpc_decryptedMessageActionDeleteMessages) {
		return false;
	}
	const auto &ids = action.c_decryptedMessageActionDeleteMessages()
		.vrandom_ids().v;
	return ids.size() == 1 && ids.front().v == service.vrandom_id().v;
}

std::optional<SecretApi::MTPDecryptedMessage> EarlyRequest(
		const PendingInbound &message) {
	const auto primes = PrimesView(message.object);
	auto from = primes.data();
	auto parsed = SecretApi::MTPDecryptedMessage();
	if (!parsed.read(from, primes.data() + primes.size())
		|| parsed.type() != SecretApi::mtpc_decryptedMessageService
		|| parsed.c_decryptedMessageService().vaction().type()
			!= SecretApi::mtpc_decryptedMessageActionResend) {
		return std::nullopt;
	}
	return parsed;
}

Request Scheduler::check(const ChatState &state, Range wire, crl::time now) {
	const auto parity = state.out ? 1 : 0;
	if ((wire.first % 2) != parity
		|| (wire.last % 2) != parity
		|| wire.first > wire.last
		|| wire.first < 0) {
		return { Status::BadBounds, {} };
	}
	const auto range = Range{ wire.first / 2, wire.last / 2 };
	const auto count = range.last - range.first + 1;
	if (count > kMaxRangeSize) {
		return { Status::TooLarge, {} };
	}
	if (now - _windowStart > kWindow) {
		_windowStart = now;
		_served = 0;
	}
	_served += count;
	return {
		(_served > kServedPerWindow) ? Status::Throttled : Status::Serve,
		range,
	};
}

bool Scheduler::defer(Range range) {
	const auto [i, added] = _deferred.emplace(range.first, range.last);
	if (!added) {
		i->second = std::max(i->second, range.last);
	}
	return added;
}

std::optional<Retry> Scheduler::take(
		const ChatState &state,
		int32 first,
		int delay) {
	const auto last = _deferred.take(first);
	if (!last || state.state != State::Ready || *last < state.hisInSeqNo) {
		return std::nullopt;
	}
	return Retry{
		{ std::max(first, state.hisInSeqNo), *last },
		std::min(2 * delay, kMaxRetryDelay),
	};
}

} // namespace SecretChats::Resend
