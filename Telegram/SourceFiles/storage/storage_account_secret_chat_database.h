#pragma once

#include "data/data_peer_id.h"

namespace Storage {

struct SecretChatChanges {
	std::optional<int32> qts;
	std::vector<SecretChatId> created;
};

} // namespace Storage
