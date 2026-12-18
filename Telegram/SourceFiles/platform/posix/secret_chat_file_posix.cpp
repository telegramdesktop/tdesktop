/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "storage/details/storage_secret_chat_file.h"

#include <QtCore/QFileInfo>
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>

namespace Storage::details {

bool SyncLogFileToDisk(QFile &file) {
	return file.flush() && ::fsync(file.handle()) == 0;
}

bool ReplaceFileAtomic(const QString &temp, const QString &target) {
	return ::rename(
		QFile::encodeName(temp).constData(),
		QFile::encodeName(target).constData()) == 0;
}

bool SyncDirectoryToDisk(const QString &path) {
	const auto dir = QFile::encodeName(QFileInfo(path).absolutePath());
	const auto fd = ::open(dir.constData(), O_RDONLY | O_DIRECTORY);
	if (fd < 0) {
		return false;
	}
	const auto result = SyncDescriptorToDisk(fd);
	const auto err = errno;
	::close(fd);
	if (result) {
		return true;
	}
	return (err == EINVAL)
		|| (err == EOPNOTSUPP)
		|| (err == ENOTSUP)
		|| (err == ENOTTY);
}

} // namespace Storage::details
