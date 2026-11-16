#pragma once

#include "secret_chats/secret_chats_store.h"

namespace SecretChats {

[[nodiscard]] std::vector<HistoryRecord>::iterator FindDeletionRecord(
	std::vector<HistoryRecord> &history,
	int64 msgId);

} // namespace SecretChats
