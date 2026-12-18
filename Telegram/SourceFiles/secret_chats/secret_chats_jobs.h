#pragma once

#include "scheme.h"

namespace SecretChats {

[[nodiscard]] size_t EncryptedMessageBytes(
	const MTPEncryptedMessage &message);

} // namespace SecretChats
