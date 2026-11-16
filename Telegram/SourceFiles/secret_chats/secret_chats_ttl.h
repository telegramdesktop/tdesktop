#pragma once

#include "base/basic_types.h"

namespace SecretChats {

struct HistoryRecord;

[[nodiscard]] bool RecordAlive(const HistoryRecord &record, TimeId now);

} // namespace SecretChats
