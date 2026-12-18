#pragma once

#include "secret_chats/secret_chats_store.h"

namespace SecretChats {

struct SentChange {
	int64 msgId = 0;
	uint64 randomId = 0;
	TimeId deadline = 0;
	bool file = false;
	bool rejected = false;
	std::optional<HistoryRecord> record;

	~SentChange() {
		if (record) {
			WipeRecord(*record);
		}
	}
};

} // namespace SecretChats
