#include "storage/details/storage_secret_chat_database_vfs.h"

#include "storage/details/storage_secret_chat_database_sql.h"

#include <QtCore/QString>
#include <cstring>
#include <string_view>
#include <vector>

#if defined(Q_OS_WIN)
#include "windows.h"
#elif defined(Q_OS_UNIX)
#include "fcntl.h"
#include "sys/stat.h"
#include "unistd.h"
#endif

namespace Storage::details {
namespace {

constexpr auto kZeroingVfsName = "secret_chats_zeroing";

auto PlatformVfs = (tdesktop_sqlite3_vfs*)nullptr;
tdesktop_sqlite3_vfs ZeroingVfs;

[[nodiscard]] int JournalOpenFlag(const char *path) {
	const auto view = std::string_view(path);
	const auto separator = view.find_last_of("/\\");
	const auto name = (separator == std::string_view::npos)
		? view
		: view.substr(separator + 1);
	if (name.ends_with("-journal")) {
		return SQLITE_OPEN_MAIN_JOURNAL;
	}
	constexpr auto kSuperJournalTail = std::string_view::size_type(12);
	const auto super = name.rfind("-mj");
	return (super != std::string_view::npos
		&& name.size() - super == kSuperJournalTail)
		? SQLITE_OPEN_SUPER_JOURNAL
		: 0;
}

[[nodiscard]] bool ZeroFile(const char *path) {
	static const char zeros[65536] = {};
	auto size = tdesktop_sqlite3_int64(0);
	const auto zeroRange = [&](const auto &writeAt) {
		for (auto offset = tdesktop_sqlite3_int64(0); offset != size;) {
			const auto remaining = size - offset;
			const auto chunk
				= (remaining >= tdesktop_sqlite3_int64(sizeof(zeros)))
				? int(sizeof(zeros))
				: int(remaining);
			if (!writeAt(offset, zeros, chunk)) {
				return false;
			}
			offset += chunk;
		}
		return true;
	};
#if defined(Q_OS_WIN)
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
	size = large.QuadPart;
	const auto zeroed = zeroRange([&](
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
	});
	return zeroed && FlushFileBuffers(raw) != FALSE;
#elif defined(Q_OS_UNIX)
	const auto descriptor = ::open(path, O_RDWR | O_NOFOLLOW);
	if (descriptor == -1) {
		return false;
	}
	const auto close = gsl::finally([&] { ::close(descriptor); });
	struct stat info;
	if (::fstat(descriptor, &info) != 0 || !S_ISREG(info.st_mode)) {
		return false;
	}
	size = tdesktop_sqlite3_int64(info.st_size);
	const auto zeroed = zeroRange([&](
			tdesktop_sqlite3_int64 offset,
			const char *data,
			int chunk) {
		auto writtenTotal = int(0);
		while (writtenTotal != chunk) {
			const auto written = ::pwrite(
				descriptor,
				data + writtenTotal,
				chunk - writtenTotal,
				off_t(offset + writtenTotal));
			if (written == -1 || written == 0) {
				return false;
			}
			writtenTotal += int(written);
		}
		return true;
	});
	return zeroed && ::fsync(descriptor) == 0;
#else
	return false;
#endif
}

int DeleteZeroingJournal(
		tdesktop_sqlite3_vfs*,
		const char *path,
		int syncDirectory) {
	if (const auto openFlag = JournalOpenFlag(path)) {
		auto exists = 0;
		if (PlatformVfs->xAccess(
			PlatformVfs,
			path,
			SQLITE_ACCESS_EXISTS,
			&exists) != SQLITE_OK
			|| (exists && !ZeroFile(path))) {
			return SQLITE_IOERR_DELETE;
		}
	}
	return PlatformVfs->xDelete(PlatformVfs, path, syncDirectory);
}

int OpenChecked(
		tdesktop_sqlite3_vfs *vfs,
		const char *path,
		tdesktop_sqlite3_file *file,
		int flags,
		int *outFlags) {
	if (!path || !(flags & SQLITE_OPEN_NOFOLLOW)) {
		return PlatformVfs->xOpen(vfs, path, file, flags, outFlags);
	}
#if defined(Q_OS_WIN)
	struct OpenedFile {
		const tdesktop_sqlite3_io_methods *methods;
		tdesktop_sqlite3_vfs *vfs;
		HANDLE handle;
		unsigned char locktype;
		short sharedLockByte;
		unsigned char ctrlFlags;
		DWORD lastErrno;
		void *shm;
		const char *zPath;
		int szChunk;
	};
	if (vfs->szOsFile < int(sizeof(OpenedFile))) {
		return SQLITE_CANTOPEN;
	}
	auto probeOut = 0;
	auto probe = std::vector<char>(std::size_t(vfs->szOsFile), 0);
	const auto probeFile = reinterpret_cast<tdesktop_sqlite3_file*>(
		probe.data());
	if (PlatformVfs->xOpen(
			PlatformVfs,
			"NUL",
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
#else
	return PlatformVfs->xOpen(vfs, path, file, flags, outFlags);
#endif
}

} // namespace

const char *RegisterZeroingVfs() {
	static const auto name = []() -> const char* {
		PlatformVfs = tdesktop_sqlite3_vfs_find(nullptr);
		if (!PlatformVfs) {
			return nullptr;
		}
		ZeroingVfs = *PlatformVfs;
		ZeroingVfs.zName = kZeroingVfsName;
		ZeroingVfs.xOpen = &OpenChecked;
		ZeroingVfs.xDelete = &DeleteZeroingJournal;
		return (tdesktop_sqlite3_vfs_register(&ZeroingVfs, 0) == SQLITE_OK)
			? kZeroingVfsName
			: nullptr;
	}();
	return name;
}

} // namespace Storage::details
