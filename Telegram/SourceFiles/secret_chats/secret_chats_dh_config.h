#pragma once

#include "base/bytes.h"
#include "secret_chats/secret_chats_task.h"

namespace Main {
class Session;
} // namespace Main

namespace SecretChats {

[[nodiscard]] Task<bool> CheckDhConfig(
	not_null<Main::Session*> session,
	bytes::const_span prime,
	int g);

} // namespace SecretChats
