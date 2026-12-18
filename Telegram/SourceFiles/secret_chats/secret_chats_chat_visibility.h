#pragma once

#include "base/basic_types.h"
#include "base/flat_map.h"

namespace SecretChats {

void TrackDeletion(
	base::flat_map<int64, int> &deleting,
	int64 msgId,
	bool add);

} // namespace SecretChats
