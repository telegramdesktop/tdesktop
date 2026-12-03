#pragma once

#include "data/data_types.h"

namespace SecretChats {

struct ChatState;
struct HistoryRecord;

[[nodiscard]] MessageFlag OutboxSendStatus(
	const ChatState &state,
	const HistoryRecord &record);

} // namespace SecretChats
