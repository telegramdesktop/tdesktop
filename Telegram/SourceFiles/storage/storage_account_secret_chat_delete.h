#pragma once

#include "storage/details/storage_secret_chat_deletion_file.h"
#include "storage/details/storage_secret_chat_log.h"

namespace Storage {

enum class DeletionProgress {
	VolatilePending,
	DurablePending,
	Complete,
	StorageUnavailable,
};

struct DeletionRecordLocation {
	int64 msgId = 0;
	uint64 randomId = 0;
	details::SecretChatLogLocation location;
};

struct DeletionHistoryRelocations {
	uint64 chatId = 0;
	std::vector<DeletionRecordLocation> records;
	bool durable = true;
};

struct DeletionResult {
	details::DeletionToken token = {};
	DeletionProgress progress = DeletionProgress::StorageUnavailable;
	bool advanced = false;
	DeletionHistoryRelocations relocations;
	[[nodiscard]] bool accepted() const {
		return progress == DeletionProgress::DurablePending
			|| progress == DeletionProgress::Complete;
	}
};

struct SecretChatDeletionState {
	struct Operation {
		details::PendingDeletion request;
		size_t nextTarget = 0;
		bool durable = false;
		std::optional<int64> verifiedLocationGeneration;
	};
	enum class Load {
		Unloaded,
		Ready,
		Unavailable,
	};
	std::vector<Operation> operations;
	quint64 generation = 0;
	size_t nextOperation = 0;
	Load load = Load::Unloaded;
	bool uncertain = false;
	bool publishing = false;
};

} // namespace Storage
