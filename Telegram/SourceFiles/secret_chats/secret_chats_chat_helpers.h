#pragma once

#include "secret_chats/secret_chats_chat.h"
#include "secret_scheme.h"

namespace SecretChats::ChatHelpers {

[[nodiscard]] QByteArray BuildWrapper(
		ChatState &state,
		int xIn,
		const SecretApi::MTPDecryptedMessage &message);

} // namespace SecretChats::ChatHelpers
