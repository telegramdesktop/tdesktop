#pragma once

#include "base/basic_types.h"

#include <QtCore/QByteArray>

namespace SecretChats {

struct ForwardStep;

struct PendingUpload {
	uint64 randomId = 0;
	uint64 fileId = 0;
	int32 fingerprint = 0;
	int32 ttl = 0;
	bool silent = false;
	QByteArray mediaTl;
	QByteArray entitiesTl;
	uint64 groupedId = 0;
	uint64 replyToRandomId = 0;
	int32 parts = 0;
	bool big = false;
	bool failed = false;
	bool cancelled = false;
	std::shared_ptr<ForwardStep> forward;
};

} // namespace SecretChats
