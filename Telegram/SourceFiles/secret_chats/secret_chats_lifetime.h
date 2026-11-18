#pragma once

#include "base/basic_types.h"

namespace SecretChats {

constexpr auto kMaxTtlDays = 365;
constexpr auto kMaxTtl = TimeId(kMaxTtlDays * 24 * 60 * 60);

[[nodiscard]] constexpr bool ExpiredAt(TimeId destroyAt, TimeId now) {
	return destroyAt > 0 && destroyAt <= now;
}

} // namespace SecretChats
