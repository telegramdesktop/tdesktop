#pragma once

#include "secret_chats/secret_chats_store.h"

namespace SecretChats {

[[nodiscard]] bool RejectedFile(const std::optional<EnvelopeFile> &file);

} // namespace SecretChats
