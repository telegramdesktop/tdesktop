/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "storage/details/storage_secret_chat_file.h"

#include <fcntl.h>

namespace Storage::details {

bool SyncDescriptorToDisk(int fd) {
	return ::fcntl(fd, F_FULLFSYNC) == 0;
}

} // namespace Storage::details
