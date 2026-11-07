#pragma once

#include "base/basic_types.h"

#include <QtCore/QByteArray>

namespace Storage {

struct SecretChatSearchSlot {
	int64 msgId = 0;
	QByteArray slot;
};

} // namespace Storage
