#pragma once

#include "secret_chats/secret_chats_search.h"

namespace SecretChats {

struct SearchSlotEntry {
	int64 msgId = 0;
	Search::Slot slot;
};

} // namespace SecretChats
