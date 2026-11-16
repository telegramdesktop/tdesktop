#pragma once

#include "base/flat_map.h"

#include <QtCore/QByteArray>
#include <vector>

namespace Storage::details {

class SecretChatLog;

[[nodiscard]] bool ShredSecretChatRecordKeys(
	SecretChatLog &log,
	base::flat_map<int64, QByteArray> &keys,
	const std::vector<int64> &msgIds);

} // namespace Storage::details
