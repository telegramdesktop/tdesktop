/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "storage/details/storage_secret_chat_keystore.h"

#include "base/bytes.h"

#include <QtCore/QDir>
#include <QtCore/QFile>

#ifdef Q_OS_WIN
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace Storage::details {

SecretChatStoreLock::~SecretChatStoreLock() {
#ifdef Q_OS_WIN
	if (_handle) {
		auto overlapped = OVERLAPPED();
		UnlockFileEx(_handle, 0, MAXDWORD, MAXDWORD, &overlapped);
		CloseHandle(_handle);
	}
#else
	if (_fd >= 0) {
		flock(_fd, LOCK_UN);
		close(_fd);
	}
#endif
}

std::unique_ptr<SecretChatStoreLock> SecretChatStoreLock::Acquire(
		const QString &basePath) {
	return AcquirePath(basePath + u"secret-chats.db.lock"_q);
}

std::unique_ptr<SecretChatStoreLock> SecretChatStoreLock::AcquirePath(
		const QString &path) {
#ifdef Q_OS_WIN
	const auto native = QDir::toNativeSeparators(path);
	const auto handle = CreateFileW(
		reinterpret_cast<const wchar_t*>(native.utf16()),
		GENERIC_READ | GENERIC_WRITE,
		FILE_SHARE_READ | FILE_SHARE_WRITE,
		nullptr,
		OPEN_ALWAYS,
		FILE_ATTRIBUTE_NORMAL,
		nullptr);
	if (handle == INVALID_HANDLE_VALUE) {
		return nullptr;
	}
	auto overlapped = OVERLAPPED();
	if (!LockFileEx(
			handle,
			LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY,
			0,
			MAXDWORD,
			MAXDWORD,
			&overlapped)) {
		CloseHandle(handle);
		return nullptr;
	}
	auto result = std::make_unique<SecretChatStoreLock>();
	result->_handle = handle;
	return result;
#else
	const auto encoded = QFile::encodeName(path);
	auto fd = -1;
	do {
		fd = open(
			encoded.constData(),
			O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW,
			0600);
	} while (fd < 0 && errno == EINTR);
	if (fd < 0) {
		return nullptr;
	}
	auto locked = 0;
	do {
		locked = flock(fd, LOCK_EX | LOCK_NB);
	} while (locked < 0 && errno == EINTR);
	if (locked < 0) {
		close(fd);
		return nullptr;
	}
	auto result = std::make_unique<SecretChatStoreLock>();
	result->_fd = fd;
	return result;
#endif
}

std::unique_ptr<SecretChatStoreLock> LockSecretChatStore(
		const QString &basePath) {
	return SecretChatStoreLock::Acquire(basePath);
}

QByteArray GenerateKeystoreSecret() {
	auto random = QByteArray(int(kKeystoreSecretSize), Qt::Uninitialized);
	bytes::set_random(bytes::make_detached_span(random));
	return random;
}

[[nodiscard]] bool RemoveSecretChatKeystoreElements(
		const QString &basePath,
		const std::vector<QByteArray> &elements) {
	if (elements.empty()) {
		return true;
	}
	const auto keystore = CreateOsKeystore(basePath);
	if (!keystore) {
		return true;
	}
	auto removed = true;
	for (const auto &element : elements) {
		if (!keystore->remove(element)
			|| !keystore->confirmsAbsent(element)) {
			removed = false;
		}
	}
	return removed;
}

[[nodiscard]] bool RemoveSecretChatKeystoreElement(const QString &basePath) {
	return RemoveSecretChatKeystoreElements(
		basePath,
		ReadSecretChatKeystoreElements(basePath));
}

} // namespace Storage::details

