#pragma once

#include "data/data_peer_id.h"

#include <QtCore/QByteArray>

namespace Storage {

struct DeferredSecretMessage {
	SecretChatId chatId;
	uint64 randomId = 0;
	QByteArray data;
};

} // namespace Storage
