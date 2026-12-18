#pragma once

#include "base/basic_types.h"
#include "base/flat_map.h"

namespace SecretChats {

using PendingReadReceipts = base::flat_map<TimeId, TimeId>;

} // namespace SecretChats
