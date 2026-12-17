#pragma once

#include "secret_chats/secret_chats_store.h"
#include "secret_scheme.h"
#include "storage/details/storage_secret_chat_deletion_snapshot.h"

#include <span>

namespace SecretChats::Deletion {

using Storage::details::DeletionOrigin;
using Storage::details::DeletionTarget;
using Storage::details::InboundDeletionWitness;
using Storage::details::PendingDeletion;
using Targets = std::vector<DeletionTarget>;
using Requests = std::vector<PendingDeletion>;
using Heads = std::vector<HistoryRecord>;

constexpr auto kInitialRetryDelay = 1000;
constexpr auto kRandomIdBatch = 256;

[[nodiscard]] std::vector<uint64> UniqueRandomIds(
	const QVector<MTPlong> &ids);

[[nodiscard]] PendingDeletion Request(
		uint64 chatId,
		DeletionOrigin origin,
		Targets targets,
		Targets pending = {},
		std::optional<InboundDeletionWitness> witness = {});
[[nodiscard]] std::optional<PendingDeletion> PeerRequest(
		uint64 chatId,
		const QVector<MTPlong> &ids,
		InboundDeletionWitness witness,
		const Fn<std::optional<Heads>(std::span<const uint64>, int64)> &query,
		const Fn<void(HistoryRecord&&)> &cache,
		const Fn<Targets(const std::vector<uint64>&)> &pending);
[[nodiscard]] bool ApplyPeer(
		uint64 randomId,
		int32 seq,
		const Fn<std::optional<bool>()> &seen,
		const Fn<Storage::DeletionResult(InboundDeletionWitness)> &apply,
		const Fn<void()> &remember);
[[nodiscard]] bool NotifyPeer(const PendingDeletion &request, State state);
[[nodiscard]] bool Matches(
		const PendingDeletion &request,
		const OutboxOp &op);
[[nodiscard]] auto Action(
		const PendingDeletion &request,
		uint64 chatId,
		State state)
-> std::optional<SecretApi::MTPDecryptedMessageAction>;

struct Completion {
	bool deliver = false;
	bool retry = false;
};

[[nodiscard]] Completion Finish(
		const Storage::DeletionResult &result,
		bool userDeletion);
[[nodiscard]] int RetryDelay(int delay, bool advanced);

class Delivery final {
public:
	void deliver(
		const ChatState &state,
		const Fn<std::optional<Requests>()> &fetch,
		const Fn<bool(const PendingDeletion&)> &send,
		const Fn<bool(const PendingDeletion&)> &consume);
	[[nodiscard]] bool full() const;
	[[nodiscard]] bool advanced() const;
	[[nodiscard]] bool retry() const;

private:
	int _delivered = 0;
	bool _retry = false;
	bool _advanced = false;

};

} // namespace SecretChats::Deletion
