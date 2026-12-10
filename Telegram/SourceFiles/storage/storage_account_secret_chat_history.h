#pragma once

#include "storage/details/storage_secret_chat_records.h"

namespace Storage {

[[nodiscard]] details::SecretChatLogLocation SecretChatPayloadLocation(
	qint64 chatId,
	qint64 msgId,
	const QByteArray &sealed);

} // namespace Storage
