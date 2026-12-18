#pragma once

#include "data/data_peer_id.h"

namespace Storage {

struct SecretChatDeadline {
	SecretChatId chat;
	int64 msgId = 0;
	TimeId deadline = 0;
};

} // namespace Storage
