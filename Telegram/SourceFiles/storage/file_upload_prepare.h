#pragma once

#include "storage/storage_folder_archive.h"

struct FilePrepareResult;

namespace Storage {

struct PreparedUploadContent {
	QByteArray bytes;
	QString path;
	ArchiveWriteResult::Status status = ArchiveWriteResult::Status::Done;
	int64 size = 0;
};

[[nodiscard]] bool NeedsUploadPreparation(const FilePrepareResult &file);
[[nodiscard]] PreparedUploadContent PrepareUploadContent(
	FilePrepareResult &file,
	int64 limit,
	Fn<bool(float64)> progress,
	Fn<QString()> reserveOutput = nullptr);

void PrepareSecretUploadContent(FilePrepareResult &file);

} // namespace Storage
