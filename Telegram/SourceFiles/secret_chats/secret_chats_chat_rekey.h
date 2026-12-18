#pragma once

namespace SecretChats {

struct ChatState;

[[nodiscard]] bool HasDhConfig(const ChatState &state);

} // namespace SecretChats
