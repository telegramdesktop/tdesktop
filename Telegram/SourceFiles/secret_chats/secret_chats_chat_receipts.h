#pragma once

#include "base/basic_types.h"

#include <optional>

namespace SecretChats {

struct ReadMark {
	TimeId date = 0;
	TimeId observed = 0;
};

} // namespace SecretChats
