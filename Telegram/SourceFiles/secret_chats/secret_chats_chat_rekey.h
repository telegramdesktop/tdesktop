#pragma once

namespace SecretChats {

struct ChatState;

[[nodiscard]] bool ReadyToRekey(const ChatState &state);

} // namespace SecretChats
