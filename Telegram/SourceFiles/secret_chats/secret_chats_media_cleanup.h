#pragma once

#include "data/data_peer_id.h"
#include "storage/cache/storage_cache_types.h"

namespace SecretChats {

struct HistoryRecord;

[[nodiscard]] std::vector<Storage::Cache::Key> MediaCacheKeys(
	SecretChatId id,
	const HistoryRecord &record);

} // namespace SecretChats
