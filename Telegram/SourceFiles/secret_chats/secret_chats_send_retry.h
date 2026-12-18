#pragma once

#include "base/basic_types.h"
#include "secret_chats/secret_chats_task.h"

namespace SecretChats {

class Chat;

void OfferFileSendRetry(
	not_null<Chat*> chat,
	Fn<Task<bool>(not_null<Chat*>)> retry);

} // namespace SecretChats
