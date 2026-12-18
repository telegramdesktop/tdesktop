#pragma once

#include "base/basic_types.h"

#include <QtCore/QString>
#include <memory>

namespace SecretChats {

struct RecordPreview {
	bool valid = false;
	TimeId date = 0;
	bool out = false;
	QString text;
	std::shared_ptr<TimeId> deadline;
};

} // namespace SecretChats
