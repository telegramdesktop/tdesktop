#pragma once

#include "base/basic_types.h"

class DocumentData;
class HistoryItem;

namespace Main {
class Session;
} // namespace Main

namespace SecretChats {

[[nodiscard]] bool ExpiredItem(not_null<const HistoryItem*> item);
[[nodiscard]] bool ThumbnailAllowed(not_null<DocumentData*> document);
[[nodiscard]] Fn<bool()> ItemAccessGuard(HistoryItem *item);
[[nodiscard]] TimeId FileExpiration(
	not_null<const Main::Session*> session,
	uint64 fileId);

} // namespace SecretChats
