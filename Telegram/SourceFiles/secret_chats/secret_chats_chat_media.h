#pragma once

#include "data/data_types.h"

namespace SecretChats {

struct HistoryRecord;

[[nodiscard]] MessageFlags MediaFlags(const HistoryRecord &record);

} // namespace SecretChats
