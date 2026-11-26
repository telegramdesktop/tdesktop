/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "platform/platform_file_utilities.h"

#include "test/test_launch_fuse.h"

#ifdef Q_OS_UNIX
#include <sys/stat.h>
#include <unistd.h>
#endif // Q_OS_UNIX

namespace Platform::File {

void UnsafeOpenUrl(const QString &url) {
	if (Test::BlockLaunch(u"UnsafeOpenUrl"_q, url)) {
		return;
	}
	Unfused::UnsafeOpenUrl(url);
}

void UnsafeOpenEmailLink(const QString &email) {
	if (Test::BlockLaunch(u"UnsafeOpenEmailLink"_q, email)) {
		return;
	}
	Unfused::UnsafeOpenEmailLink(email);
}

bool UnsafeShowOpenWithDropdown(const QString &filepath) {
	if (Test::BlockLaunch(u"UnsafeShowOpenWithDropdown"_q, filepath)) {
		return true;
	}
	return Unfused::UnsafeShowOpenWithDropdown(filepath);
}

bool UnsafeShowOpenWith(const QString &filepath) {
	if (Test::BlockLaunch(u"UnsafeShowOpenWith"_q, filepath)) {
		return true;
	}
	return Unfused::UnsafeShowOpenWith(filepath);
}

void UnsafeLaunch(const QString &filepath) {
	if (Test::BlockLaunch(u"UnsafeLaunch"_q, filepath)) {
		return;
	}
	Unfused::UnsafeLaunch(filepath);
}

void CloseAndRemoveIfUnmoved(QFile &file) {
#ifdef Q_OS_UNIX
	const auto path = QFile::encodeName(file.fileName());
	struct stat opened = {};
	struct stat entry = {};
	// Unlink before close(), so its flush stays out of the check window.
	if (fstat(file.handle(), &opened) == 0
		&& lstat(path.constData(), &entry) == 0
		&& opened.st_dev == entry.st_dev
		&& opened.st_ino == entry.st_ino) {
		unlink(path.constData());
	}
	file.close();
#else
	// Qt opens without FILE_SHARE_DELETE, so the open file can't be moved.
	file.close();
	file.remove();
#endif // Q_OS_UNIX
}

} // namespace Platform::File
