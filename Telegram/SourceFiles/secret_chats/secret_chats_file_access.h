#pragma once

#include "base/basic_types.h"

class HistoryItem;

namespace SecretChats {

[[nodiscard]] bool ExpiredItem(not_null<const HistoryItem*> item);
[[nodiscard]] Fn<bool()> ItemAccessGuard(HistoryItem *item);

} // namespace SecretChats
