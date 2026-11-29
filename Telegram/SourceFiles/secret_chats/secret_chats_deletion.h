#pragma once

#include "storage/storage_account_secret_chat_delete.h"

namespace SecretChats {

enum class InboundAdmission {
	Accepted,
	Defer,
	UnknownKey,
	RetryStorage,
};

} // namespace SecretChats
