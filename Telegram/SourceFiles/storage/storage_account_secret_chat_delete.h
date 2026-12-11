#pragma once

#include "storage/details/storage_secret_chat_deletion_snapshot.h"
#include "storage/details/storage_secret_chat_records.h"

namespace Storage {
namespace details {
class SecretChatDatabase;
} // namespace details


enum class DeletionProgress {
	VolatilePending,
	DurablePending,
	Complete,
	StorageUnavailable,
	Invalid,
};

struct DeletionResult {
	details::DeletionToken token = {};
	DeletionProgress progress = DeletionProgress::StorageUnavailable;
	bool advanced = false;
	[[nodiscard]] bool accepted() const {
		return progress == DeletionProgress::DurablePending
			|| progress == DeletionProgress::Complete;
	}
};

struct SecretChatDeletionState {
	struct Operation {
		details::PendingDeletion request;
		qint64 row = 0;
		size_t nextTarget = 0;
		bool durable = false;
		bool notifyPeer = false;
	};
	enum class Load {
		Unloaded,
		Ready,
		Unavailable,
	};
	std::vector<Operation> operations;
	size_t nextOperation = 0;
	Load load = Load::Unloaded;
	bool uncertain = false;
	bool publishing = false;
};

[[nodiscard]] bool ErasePendingDeletion(
	details::SecretChatDatabase &db,
	const SecretChatDeletionState::Operation &op);

} // namespace Storage
