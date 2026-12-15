/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "storage/details/storage_secret_chat_file.h"

#include "secret_chats/secret_chats_encryption.h"

#include <QtCore/QFile>
#include <QtCore/QFileDevice>
#include <openssl/crypto.h>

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

bool SyncPathToDisk(const QString &path) {
	auto file = QFile(path);
	if (!file.open(QIODevice::ReadWrite | QIODevice::ExistingOnly)) {
		return false;
	}
	return SyncDescriptorToDisk(file.handle());
}

bool SyncOpenFileToDisk(QFile &file) {
	if (!file.flush()) {
		return false;
	}
	return SyncDescriptorToDisk(file.handle());
}

bool EqualBytes(const QByteArray &a, const QByteArray &b) {
	return (a.size() == b.size())
		&& (CRYPTO_memcmp(
			a.constData(),
			b.constData(),
			a.size()) == 0);
}

} // namespace Storage::details
