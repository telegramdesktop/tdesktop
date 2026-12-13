#pragma once

#include "base/basic_types.h"

namespace SecretChats {

class Chat;

void OfferFileSendRetry(
	not_null<Chat*> chat,
	Fn<bool(not_null<Chat*>)> retry);

} // namespace SecretChats
