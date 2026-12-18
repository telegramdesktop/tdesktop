#pragma once

#include "base/basic_types.h"
#include "base/flat_map.h"

#include <memory>

namespace SecretChats {

struct HistoryRecord;

[[nodiscard]] bool RecordAlive(
	const HistoryRecord *cached,
	const base::flat_map<int64, std::weak_ptr<TimeId>> &deadlines,
	int64 msgId,
	TimeId now);

} // namespace SecretChats
