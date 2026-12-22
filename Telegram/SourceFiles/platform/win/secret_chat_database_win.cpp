#include "storage/details/storage_secret_chat_database_sql.h"

#include <QtCore/QString>
#include <cstring>
#include <vector>
#include <windows.h>

namespace Storage::details::sql {

bool ZeroJournal(const char *path) {
	const auto wide = QString::fromUtf8(path).toStdWString();
	const auto raw = CreateFileW(
		wide.c_str(),
		GENERIC_READ | GENERIC_WRITE,
		FILE_SHARE_READ | FILE_SHARE_WRITE,
		nullptr,
		OPEN_EXISTING,
		FILE_FLAG_OPEN_REPARSE_POINT,
		nullptr);
	if (raw == INVALID_HANDLE_VALUE) {
		return false;
	}
	const auto close = gsl::finally([&] { CloseHandle(raw); });
	auto tag = FILE_ATTRIBUTE_TAG_INFO();
	if (!GetFileInformationByHandleEx(
			raw,
			FileAttributeTagInfo,
			&tag,
			DWORD(sizeof(tag)))
		|| (tag.FileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT
			| FILE_ATTRIBUTE_DIRECTORY))) {
		return false;
	}
	auto large = LARGE_INTEGER();
	if (!GetFileSizeEx(raw, &large)) {
		return false;
	}
	const auto size = large.QuadPart;
	const auto writeAt = [&](
			tdesktop_sqlite3_int64 offset,
			const char *data,
			int chunk) {
		auto position = LARGE_INTEGER();
		position.QuadPart = offset;
		if (!SetFilePointerEx(raw, position, nullptr, FILE_BEGIN)) {
			return false;
		}
		auto writtenTotal = DWORD(0);
		while (writtenTotal != DWORD(chunk)) {
			auto written = DWORD(0);
			if (!WriteFile(
					raw,
					data + writtenTotal,
					DWORD(chunk) - writtenTotal,
					&written,
					nullptr)
				|| !written) {
				return false;
			}
			writtenTotal += written;
		}
		return true;
	};
	const auto sync = [&] {
		return FlushFileBuffers(raw) != FALSE;
	};
	return ZeroJournalRange(size, writeAt, sync);
}

int OpenNoFollow(
		tdesktop_sqlite3_vfs *platform,
		tdesktop_sqlite3_vfs *vfs,
		const char *path,
		tdesktop_sqlite3_file *file,
		int flags,
		int *outFlags) {
	struct OpenedFile {
		const tdesktop_sqlite3_io_methods *methods = nullptr;
		tdesktop_sqlite3_vfs *vfs = nullptr;
		HANDLE handle = nullptr;
		unsigned char locktype = 0;
		short sharedLockByte = 0;
		unsigned char ctrlFlags = 0;
		DWORD lastErrno = 0;
		void *shm = nullptr;
		const char *zPath = nullptr;
		int szChunk = 0;
	};
	if (vfs->szOsFile < int(sizeof(OpenedFile))) {
		return SQLITE_CANTOPEN;
	}
	const auto probeName = tdesktop_sqlite3_create_filename(
		"NUL",
		"",
		"",
		0,
		nullptr);
	if (!probeName) {
		return SQLITE_NOMEM;
	}
	const auto freeProbeName = gsl::finally([&] {
		tdesktop_sqlite3_free_filename(probeName);
	});
	auto probeOut = 0;
	auto probe = std::vector<char>(std::size_t(vfs->szOsFile), 0);
	const auto probeFile = reinterpret_cast<tdesktop_sqlite3_file*>(
		probe.data());
	if (platform->xOpen(
			platform,
			probeName,
			probeFile,
			SQLITE_OPEN_READONLY | SQLITE_OPEN_MAIN_DB,
			&probeOut) != SQLITE_OK
		|| !probeFile->pMethods) {
		return SQLITE_CANTOPEN;
	}
	const auto methods = probeFile->pMethods;
	methods->xClose(probeFile);
	const auto wide = QString::fromUtf8(path).toStdWString();
	const auto readWrite = (flags & SQLITE_OPEN_READWRITE) != 0;
	const auto exclusive = (flags & SQLITE_OPEN_EXCLUSIVE) != 0;
	const auto attributes = ((flags & SQLITE_OPEN_DELETEONCLOSE) != 0)
		? (FILE_ATTRIBUTE_TEMPORARY | FILE_ATTRIBUTE_HIDDEN
			| FILE_FLAG_DELETE_ON_CLOSE | FILE_FLAG_OPEN_REPARSE_POINT)
		: (FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT);
	const auto disposition = exclusive
		? CREATE_NEW
		: ((flags & SQLITE_OPEN_CREATE) != 0 ? OPEN_ALWAYS : OPEN_EXISTING);
	auto handle = CreateFileW(
		wide.c_str(),
		readWrite ? (GENERIC_READ | GENERIC_WRITE) : GENERIC_READ,
		FILE_SHARE_READ | FILE_SHARE_WRITE,
		nullptr,
		disposition,
		attributes,
		nullptr);
	auto readonly = !readWrite;
	if (handle == INVALID_HANDLE_VALUE && readWrite && !exclusive) {
		handle = CreateFileW(
			wide.c_str(),
			GENERIC_READ,
			FILE_SHARE_READ | FILE_SHARE_WRITE,
			nullptr,
			OPEN_EXISTING,
			attributes,
			nullptr);
		readonly = handle != INVALID_HANDLE_VALUE;
	}
	if (handle == INVALID_HANDLE_VALUE) {
		return SQLITE_CANTOPEN;
	}
	auto tag = FILE_ATTRIBUTE_TAG_INFO();
	if (!GetFileInformationByHandleEx(
			handle,
			FileAttributeTagInfo,
			&tag,
			DWORD(sizeof(tag)))
		|| (tag.FileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT
			| FILE_ATTRIBUTE_DIRECTORY))) {
		CloseHandle(handle);
		return SQLITE_CANTOPEN;
	}
	std::memset(file, 0, std::size_t(vfs->szOsFile));
	const auto opened = reinterpret_cast<OpenedFile*>(file);
	opened->methods = methods;
	opened->vfs = vfs;
	opened->handle = handle;
	opened->zPath = path;
	opened->ctrlFlags = static_cast<unsigned char>(
		(readonly ? 0x02 : 0)
			| ((flags & SQLITE_OPEN_MAIN_DB) != 0 ? 0x10 : 0));
	if (outFlags) {
		*outFlags = readonly
			? SQLITE_OPEN_READONLY
			: SQLITE_OPEN_READWRITE;
	}
	return SQLITE_OK;
}

} // namespace Storage::details::sql
