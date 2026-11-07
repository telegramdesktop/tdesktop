#pragma once

#include "storage/details/storage_secret_chat_log.h"

#include <QtCore/QByteArray>

namespace Storage {

struct SecretChatHistoryEntry {
	int64 msgId = 0;
	QByteArray payload;
	bool sealed = false;
	details::SecretChatLogLocation location;
};

} // namespace Storage
