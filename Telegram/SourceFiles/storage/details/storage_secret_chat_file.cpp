/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "storage/details/storage_secret_chat_file.h"

#include "secret_chats/secret_chats_encryption.h"

#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QFileDevice>
#include <QtCore/QFileInfo>
#include <openssl/crypto.h>

#ifndef Q_OS_WIN
#include <fcntl.h>
#include <unistd.h>
#endif // !Q_OS_WIN

#ifdef Q_OS_WIN
#include <io.h>
#include <windows.h>
#endif // Q_OS_WIN

namespace Storage::details {

FileReadResult::FileReadResult(
	FileReadStatus status,
	QByteArray data)
: status(status)
, data(std::move(data)) {
}

FileReadResult::FileReadResult(FileReadResult &&other) noexcept
: status(other.status)
, data(std::move(other.data)) {
}

FileReadResult &FileReadResult::operator=(
		FileReadResult &&other) noexcept {
	if (this != &other) {
		SecretChats::WipeAndClear(data);
		status = other.status;
		data = std::move(other.data);
	}
	return *this;
}

FileReadResult::~FileReadResult() {
	SecretChats::WipeAndClear(data);
}

#ifndef Q_OS_WIN
namespace {

bool SyncDescriptorToDisk(int fd) {
#ifdef Q_OS_MAC
	return ::fcntl(fd, F_FULLFSYNC) == 0;
#else // Q_OS_MAC
	return ::fsync(fd) == 0;
#endif // Q_OS_MAC
}

} // namespace
#endif // Q_OS_WIN

bool SyncPathToDisk(const QString &path) {
	auto file = QFile(path);
	if (!file.open(QIODevice::ReadWrite | QIODevice::ExistingOnly)) {
		return false;
	}
#ifdef Q_OS_WIN
	const auto handle = HANDLE(_get_osfhandle(file.handle()));
	return handle != INVALID_HANDLE_VALUE
		&& FlushFileBuffers(
		handle) != 0;
#else // Q_OS_WIN
	return SyncDescriptorToDisk(file.handle());
#endif // Q_OS_WIN
}

bool SyncOpenFileToDisk(QFile &file) {
	if (!file.flush()) {
		return false;
	}
#ifdef Q_OS_WIN
	const auto handle = HANDLE(_get_osfhandle(file.handle()));
	return handle != INVALID_HANDLE_VALUE
		&& FlushFileBuffers(
		handle) != 0;
#else // Q_OS_WIN
	return SyncDescriptorToDisk(file.handle());
#endif // Q_OS_WIN
}

bool EqualBytes(const QByteArray &a, const QByteArray &b) {
	return (a.size() == b.size())
		&& (CRYPTO_memcmp(
			a.constData(),
			b.constData(),
			a.size()) == 0);
}

bool ReplaceFileAtomic(const QString &temp, const QString &target) {
#ifdef Q_OS_WIN
	const auto result = MoveFileExW(
		reinterpret_cast<const wchar_t*>(
			QDir::toNativeSeparators(temp).utf16()),
		reinterpret_cast<const wchar_t*>(
			QDir::toNativeSeparators(target).utf16()),
		MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
	return result != 0;
#else // Q_OS_WIN
	return ::rename(
		QFile::encodeName(temp).constData(),
		QFile::encodeName(target).constData()) == 0;
#endif // Q_OS_WIN
}

bool SyncDirectoryToDisk(const QString &path) {
#ifdef Q_OS_WIN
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
#else // Q_OS_WIN
	const auto dir = QFile::encodeName(QFileInfo(path).absolutePath());
	const auto fd = ::open(dir.constData(), O_RDONLY | O_DIRECTORY);
	if (fd < 0) {
		return false;
	}
	const auto result = SyncDescriptorToDisk(fd);
	::close(fd);
	return result;
#endif // Q_OS_WIN
}

} // namespace Storage::details
