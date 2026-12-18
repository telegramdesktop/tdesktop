#pragma once

#include "scheme.h"

namespace SecretChats {

struct LiveBatch {
	QVector<MTPEncryptedMessage> messages;
	int32 firstQts = 0;
	uint64 ticket = 0;
	size_t bytes = 0;
};

} // namespace SecretChats
