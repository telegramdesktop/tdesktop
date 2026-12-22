#include "secret_chats/secret_chats_deletion_core.h"

namespace SecretChats::Deletion {
namespace {

constexpr auto kDeliveryBatch = 256;
constexpr auto kMaxRetryDelay = 30000;

} // namespace

PendingDeletion Request(
		uint64 chatId,
		DeletionOrigin origin,
		Targets targets,
		Targets pending,
		std::optional<InboundDeletionWitness> witness) {
	targets.insert(end(targets), begin(pending), end(pending));
	if (origin != DeletionOrigin::Expired) {
		ranges::sort(targets);
		targets.erase(
			std::unique(begin(targets), end(targets)),
			end(targets));
	}
	return {
		.chatId = chatId,
		.origin = origin,
		.inbound = witness,
		.targets = std::move(targets),
	};
}

std::vector<uint64> UniqueRandomIds(const QVector<MTPlong> &ids) {
	auto result = std::vector<uint64>();
	result.reserve(ids.size());
	for (const auto &id : ids) {
		if (id.v) {
			result.push_back(uint64(id.v));
		}
	}
	ranges::sort(result);
	result.erase(std::unique(begin(result), end(result)), end(result));
	return result;
}

Task<std::optional<PendingDeletion>> PeerRequest(
		uint64 chatId,
		const QVector<MTPlong> &ids,
		InboundDeletionWitness witness,
		const Fn<Task<std::optional<Heads>>(
			std::span<const uint64>, int64)> &query,
		const Fn<void(HistoryRecord&&)> &cache,
		const Fn<Targets(const std::vector<uint64>&)> &pending) {
	auto targets = Targets();
	const auto wanted = UniqueRandomIds(ids);
	auto left = std::span<const uint64>(wanted);
	while (!left.empty()) {
		const auto batch = left.first(
			std::min(
				left.size(),
				size_t(kRandomIdBatch)));
		left = left.subspan(batch.size());
		auto first = int64(1);
		while (true) {
			auto records = co_await query(batch, first);
			if (!records) {
				co_return std::nullopt;
			} else if (records->empty()) {
				break;
			}
			const auto last = records->back().msgId;
			for (auto &record : *records) {
				if (ranges::binary_search(batch, record.randomId)) {
					targets.push_back({ record.msgId, record.randomId });
					cache(std::move(record));
				}
			}
			if (last == std::numeric_limits<int64>::max()) {
				break;
			}
			first = last + 1;
		}
	}
	co_return Request(
		chatId,
		DeletionOrigin::Peer,
		std::move(targets),
		pending(wanted),
		witness);
}

Task<bool> ApplyPeer(
		uint64 randomId,
		int32 seq,
		const Fn<Task<std::optional<bool>>()> &seen,
		const Fn<Task<Storage::DeletionResult>(
			InboundDeletionWitness)> &apply,
		const Fn<void()> &remember) {
	const auto duplicate = co_await seen();
	if (!duplicate) {
		co_return false;
	} else if (*duplicate) {
		co_return true;
	}
	if (!(co_await apply({ randomId, std::max(seq, 0) })).accepted()) {
		co_return false;
	}
	remember();
	co_return true;
}

bool NotifyPeer(const PendingDeletion &request, State state) {
	return request.origin == DeletionOrigin::User && state == State::Ready;
}

bool Matches(const PendingDeletion &request, const OutboxOp &op) {
	return ranges::binary_search(
		request.targets,
		DeletionTarget{ op.msgId, op.randomId });
}

auto Action(const PendingDeletion &request, uint64 chatId, State state)
-> std::optional<SecretApi::MTPDecryptedMessageAction> {
	if (state != State::Ready || request.chatId != chatId) {
		return std::nullopt;
	}
	auto ids = QVector<MTPlong>();
	ids.reserve(request.targets.size());
	for (const auto &target : request.targets) {
		ids.push_back(MTP_long(target.randomId));
	}
	return SecretApi::MTP_decryptedMessageActionDeleteMessages(
		MTP_vector<MTPlong>(std::move(ids)));
}

Completion Finish(const Storage::DeletionResult &result, bool userDeletion) {
	return {
		.deliver = result.accepted() && userDeletion,
		.retry = result.accepted()
			&& result.advanced
			&& result.token != Storage::details::DeletionToken(),
	};
}

int RetryDelay(int delay, bool advanced) {
	return advanced
		? kInitialRetryDelay
		: std::min(delay * 2, kMaxRetryDelay);
}

Task<> Delivery::deliver(
		const ChatState &state,
		const Fn<Task<std::optional<Requests>>()> &fetch,
		const Fn<Task<bool>(const PendingDeletion&)> &send,
		const Fn<Task<bool>(const PendingDeletion&)> &consume) {
	while (!full()) {
		auto pending = co_await fetch();
		if (!pending) {
			_retry = true;
			co_return;
		} else if (pending->empty()) {
			co_return;
		}
		for (auto &request : *pending) {
			const auto remaining = kDeliveryBatch - _delivered;
			if (int(request.targets.size()) > remaining) {
				request.targets.resize(remaining);
			}
			auto done = false;
			if (state.state == State::Closed) {
				done = co_await consume(request);
			} else {
				done = co_await send(request);
			}
			if (!done) {
				_retry = true;
				co_return;
			}
			_advanced = true;
			_delivered += int(request.targets.size());
			if (full()) {
				_retry = true;
				co_return;
			}
		}
	}
}

bool Delivery::full() const {
	return _delivered >= kDeliveryBatch;
}

bool Delivery::advanced() const {
	return _advanced;
}

bool Delivery::retry() const {
	return _retry;
}

} // namespace SecretChats::Deletion
