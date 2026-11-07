#pragma once

#include "storage/details/storage_secret_chat_log.h"

namespace SecretChats {

struct HistoryRecord;

[[nodiscard]] Storage::details::SecretChatLogLocation HistoryPayloadLocation(
	const HistoryRecord &record);

} // namespace SecretChats
