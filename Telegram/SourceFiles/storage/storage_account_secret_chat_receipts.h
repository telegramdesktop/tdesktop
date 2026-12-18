#pragma once

#include "data/data_peer_id.h"

namespace Storage {

namespace details {
class SecretChatDatabase;
} // namespace details

[[nodiscard]] auto ReadPendingDeadline(
	not_null<details::SecretChatDatabase*> db,
	SecretChatId id,
	int64 msgId,
	uint64 randomId) -> std::optional<TimeId>;

} // namespace Storage
