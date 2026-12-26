#pragma once

#include "base/basic_types.h"

struct SecretChatTtlParts {
	int days = 0;
	int hours = 0;
	int minutes = 0;
	int seconds = 0;
};

[[nodiscard]] SecretChatTtlParts SecretChatTtlPartsFrom(TimeId ttl);
[[nodiscard]] TimeId SecretChatTtlSeconds(SecretChatTtlParts parts);

namespace SecretChats {

enum class TimerFormat {
	Full,
	Short,
	Badge,
};

[[nodiscard]] QString TimerText(
	TimeId ttl,
	TimerFormat format = TimerFormat::Full);

} // namespace SecretChats
