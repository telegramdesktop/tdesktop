/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "platform/platform_file_utilities.h"

#include "test/test_launch_fuse.h"

#include <QtGui/QDesktopServices>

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

void UnsafeOpenExternalAppUrl(const QUrl &url) {
	if (!::File::IsExternalAppUrlAllowed(url)
		|| Test::BlockLaunch(
			u"UnsafeOpenExternalAppUrl"_q,
			url.toString(QUrl::FullyEncoded))) {
		return;
	}
	QDesktopServices::openUrl(url);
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

bool IsUnmoved(const QFile &file) {
#ifdef Q_OS_UNIX
	const auto path = QFile::encodeName(file.fileName());
	struct stat opened = {};
	struct stat entry = {};
	return (fstat(file.handle(), &opened) == 0)
		&& (lstat(path.constData(), &entry) == 0)
		&& (opened.st_dev == entry.st_dev)
		&& (opened.st_ino == entry.st_ino);
#else
	// Qt opens without FILE_SHARE_DELETE, so the open file can't be moved.
	return true;
#endif // Q_OS_UNIX
}

void CloseAndRemoveIfUnmoved(QFile &file) {
#ifdef Q_OS_UNIX
	// Unlink before close(), so its flush stays out of the check window.
	if (IsUnmoved(file)) {
		unlink(QFile::encodeName(file.fileName()).constData());
	}
	file.close();
#else
	file.close();
	file.remove();
#endif // Q_OS_UNIX
}

} // namespace Platform::File
