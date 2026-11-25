#pragma once

#include "storage/details/storage_secret_chat_deletion_snapshot.h"

namespace SecretChats {

struct HistoryRecord;

[[nodiscard]] Storage::details::DeletionTarget DeletionTargetFor(
	const HistoryRecord &record);

} // namespace SecretChats
