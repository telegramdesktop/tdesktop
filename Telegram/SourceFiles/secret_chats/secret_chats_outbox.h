#pragma once

#include "base/expected.h"
#include "secret_chats/secret_chats_store.h"
#include "secret_scheme.h"

namespace SecretChats {

enum class OutboxError {
	Invalid,
	StorageUnavailable,
};

namespace ChatHelpers {

[[nodiscard]] QByteArray BuildWrapper(
		ChatState &state,
		const SecretApi::MTPDecryptedMessage &message);
[[nodiscard]] QByteArray BuildWrapper(
		int layer,
		int inSeqNo,
		int outSeqNo,
		const SecretApi::MTPDecryptedMessage &message);

} // namespace ChatHelpers

namespace Outbox {

enum class Failure {
	Close,
	Retry,
	Fail,
};

struct Pending {
	uint64 randomId = 0;
	int32 seq = 0;
	bool send = false;
};

using ReadWrapper = Fn<base::expected<QByteArray, OutboxError>(
	const OutboxOp&)>;

void Enqueue(ChatState &state, OutboxOp &&op);
void Rollback(ChatState &state);
[[nodiscard]] auto StoredWrapper(const OutboxOp &op, QByteArray entry)
-> base::expected<QByteArray, OutboxError>;
[[nodiscard]] OutboxOp *Find(ChatState &state, uint64 randomId);
[[nodiscard]] std::vector<uint64> Acknowledge(ChatState &state);
[[nodiscard]] bool CanFinish(
		const OutboxOp *op,
		const std::optional<EnvelopeFile> &file);
[[nodiscard]] auto Finish(
		ChatState &state,
		uint64 randomId,
		const std::optional<EnvelopeFile> &file,
		const ReadWrapper &read)
-> base::expected<OutboxOp*, OutboxError>;
[[nodiscard]] Failure OnFailure(
		base::flat_map<uint64, int> &retries,
		uint64 randomId,
		const QString &type);
[[nodiscard]] auto Replacement(
		const ChatState &state,
		const OutboxOp &op)
-> base::expected<OutboxOp, OutboxError>;
[[nodiscard]] std::vector<Pending> ApplyReplacements(
		ChatState &state,
		std::vector<OutboxOp> &&replacements,
		base::flat_map<uint64, int> &retries,
		const Fn<bool(uint64)> &inFlight);

} // namespace Outbox
} // namespace SecretChats
