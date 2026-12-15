/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "storage/details/storage_secret_chat_file.h"

#include <QtCore/QDir>
#include <QtCore/QFileInfo>
#include <io.h>
#include <windows.h>

namespace Storage::details {

bool SyncDescriptorToDisk(int fd) {
	const auto handle = HANDLE(_get_osfhandle(fd));
	return handle != INVALID_HANDLE_VALUE && FlushFileBuffers(handle) != 0;
}

bool SyncLogFileToDisk(QFile &file) {
	return SyncOpenFileToDisk(file);
}

bool ReplaceFileAtomic(const QString &temp, const QString &target) {
	const auto result = MoveFileExW(
		reinterpret_cast<const wchar_t*>(
			QDir::toNativeSeparators(temp).utf16()),
		reinterpret_cast<const wchar_t*>(
			QDir::toNativeSeparators(target).utf16()),
		MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
	return result != 0;
}

bool SyncDirectoryToDisk(const QString &path) {
	const auto directory = QDir::toNativeSeparators(
		QFileInfo(path).absolutePath());
	const auto handle = CreateFileW(
		reinterpret_cast<const wchar_t*>(directory.utf16()),
		GENERIC_READ | GENERIC_WRITE,
		FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
		nullptr,
		OPEN_EXISTING,
		FILE_FLAG_BACKUP_SEMANTICS,
		nullptr);
	if (handle == INVALID_HANDLE_VALUE) {
		return false;
	}
	const auto result = FlushFileBuffers(handle) != 0;
	CloseHandle(handle);
	return result;
}

} // namespace Storage::details
