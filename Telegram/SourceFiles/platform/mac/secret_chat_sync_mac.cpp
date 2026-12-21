/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "storage/details/storage_secret_chat_file.h"

#include <cerrno>
#include <fcntl.h>
#include <unistd.h>

namespace Storage::details {

bool SyncDescriptorToDisk(int fd, SyncMode mode) {
	if (mode == SyncMode::Barrier) {
		if (::fcntl(fd, F_BARRIERFSYNC) == 0) {
			return true;
		}
		if (errno != ENOTSUP && errno != EINVAL && errno != ENOTTY) {
			return false;
		}
	}
	if (::fcntl(fd, F_FULLFSYNC) == 0) {
		return true;
	}
	if (errno == ENOTSUP || errno == EINVAL || errno == ENOTTY) {
		return ::fsync(fd) == 0;
	}
	return false;
}

} // namespace Storage::details
