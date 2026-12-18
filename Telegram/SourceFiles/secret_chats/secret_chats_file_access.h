#pragma once

#include "base/basic_types.h"

class DocumentData;
class HistoryItem;

namespace SecretChats {

[[nodiscard]] bool ExpiredItem(not_null<const HistoryItem*> item);
[[nodiscard]] bool ThumbnailAllowed(not_null<DocumentData*> document);
[[nodiscard]] Fn<bool()> ItemAccessGuard(HistoryItem *item);

} // namespace SecretChats
