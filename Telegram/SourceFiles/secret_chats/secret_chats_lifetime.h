#pragma once

#include "base/basic_types.h"

namespace SecretChats {

[[nodiscard]] constexpr bool ExpiredAt(TimeId destroyAt, TimeId now) {
	return destroyAt > 0 && destroyAt <= now;
}

} // namespace SecretChats
