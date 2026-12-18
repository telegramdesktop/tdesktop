#pragma once

#include "base/flat_map.h"
#include "storage/details/storage_secret_chat_deletion_snapshot.h"
#include "storage/details/storage_secret_chat_records.h"

namespace Storage {
namespace details {
class SecretChatDatabase;
} // namespace details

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
	base::flat_map<quint64, std::vector<qint64>> hidden;
	size_t nextOperation = 0;
	Load load = Load::Unloaded;
	bool uncertain = false;
	bool publishing = false;
};

[[nodiscard]] bool ErasePendingDeletion(
	details::SecretChatDatabase &db,
	const SecretChatDeletionState::Operation &op);

} // namespace Storage
