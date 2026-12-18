#pragma once

namespace SecretChats {

struct ChatState;

[[nodiscard]] bool HasValidDhConfig(const ChatState &state);

} // namespace SecretChats
