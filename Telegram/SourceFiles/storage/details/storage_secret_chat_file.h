/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/basic_types.h"

#include <QtCore/QByteArray>
#include <QtCore/QFile>
#include <QtCore/QString>

namespace Storage::details {

enum class FileReadStatus {
	Ok,
	Missing,
	Unreadable,
	Damaged,
};

struct FileReadResult {
	FileReadResult() = default;
	explicit FileReadResult(
		FileReadStatus status,
		QByteArray data = QByteArray());

	FileReadResult(FileReadResult &&other) noexcept;
	FileReadResult &operator=(FileReadResult &&other) noexcept;
	FileReadResult(const FileReadResult &other) = delete;
	FileReadResult &operator=(const FileReadResult &other) = delete;

	~FileReadResult();

	FileReadStatus status = FileReadStatus::Missing;
	QByteArray data;
};


enum class SyncMode {
	Full,
	Barrier,
};

[[nodiscard]] bool SyncDescriptorToDisk(
	int fd,
	SyncMode mode = SyncMode::Full);

[[nodiscard]] bool SyncLogFileToDisk(QFile &file);

[[nodiscard]] bool SyncPathToDisk(const QString &path);

[[nodiscard]] bool SyncOpenFileToDisk(QFile &file);

[[nodiscard]] bool EqualBytes(
	const QByteArray &a,
	const QByteArray &b);

[[nodiscard]] bool ReplaceFileAtomic(
	const QString &temp,
	const QString &target);

[[nodiscard]] bool SyncDirectoryToDisk(const QString &path);

[[nodiscard]] bool OrderJournalWrites(const QString &path);

[[nodiscard]] bool WithDirectorySync(
	const QString &path,
	const Fn<bool()> &operation);

} // namespace Storage::details
