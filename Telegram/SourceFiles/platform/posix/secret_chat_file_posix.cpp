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

namespace {

[[nodiscard]] bool UnsupportedDirectorySync(int error) {
	return (error == EINVAL)
		|| (error == EOPNOTSUPP)
		|| (error == ENOTSUP)
		|| (error == ENOTTY);
}

[[nodiscard]] bool SyncDirectory(int fd) {
	return SyncDescriptorToDisk(fd) || UnsupportedDirectorySync(errno);
}

template <typename Callback>
[[nodiscard]] bool WithParentDirectory(const QString &path, Callback action) {
	const auto dir = QFile::encodeName(QFileInfo(path).absolutePath());
	const auto fd = ::open(
		dir.constData(),
		O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (fd < 0) {
		return false;
	}
	const auto close = gsl::finally([&] { ::close(fd); });
	return action(fd);
}

} // namespace

bool SyncDirectoryToDisk(const QString &path) {
	return WithParentDirectory(path, SyncDirectory);
}

bool WithDirectorySync(const QString &path, const Fn<bool()> &operation) {
	return WithParentDirectory(path, [&](int fd) {
		return SyncDirectory(fd) && operation() && SyncDirectory(fd);
	});
}

bool OrderJournalWrites(const QString &path) {
	return WithParentDirectory(path, [](int fd) {
		return SyncDescriptorToDisk(fd, SyncMode::Barrier)
			|| UnsupportedDirectorySync(errno);
	});
}

} // namespace Storage::details
