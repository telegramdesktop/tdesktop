#pragma once

#include "base/basic_types.h"

#include <QtCore/QByteArray>

namespace Storage::details {

struct SecretChatPendingDeadline {
	int64 msgId = 0;
	uint64 randomId = 0;
	TimeId deadline = 0;
};

struct SecretChatLogOp {
	enum class Type : qint32 {
		Append = 1,
		Update = 2,
		Remove = 3,
		Clear = 4,
		Format = 5,
		AppendBatch = 6,
	};

	Type type = Type::Append;
	qint64 key = 0;
	QByteArray payload;
};

struct SecretChatLogLocation {
	int64 offset = -1;
	int64 seq = 0;
	QByteArray mac;

	[[nodiscard]] bool valid() const {
		return (offset >= 0) && (seq > 0) && (mac.size() == 32);
	}
};

struct SecretChatLogEntry {
	qint64 key = 0;
	QByteArray payload;
	SecretChatLogLocation location;
};

} // namespace Storage::details
