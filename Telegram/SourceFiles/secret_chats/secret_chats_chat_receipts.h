#pragma once

#include "base/basic_types.h"

#include <optional>

namespace SecretChats {

struct ReadMark {
	std::optional<TimeId> date;
	TimeId observed = 0;
};

} // namespace SecretChats
