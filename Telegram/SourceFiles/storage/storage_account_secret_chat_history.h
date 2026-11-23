#pragma once

#include "storage/details/storage_secret_chat_log.h"

namespace Storage {

[[nodiscard]] details::SecretChatLogLocation SecretChatPayloadLocation(
	qint64 msgId,
	const QByteArray &sealed);

} // namespace Storage
