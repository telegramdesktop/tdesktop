#include "storage/details/storage_secret_chat_database_vfs.h"

#include "storage/details/storage_secret_chat_database_sql.h"
#include "storage/details/storage_secret_chat_file.h"

#include <string_view>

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
	return name.ends_with("-journal") ? SQLITE_OPEN_MAIN_JOURNAL : 0;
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
			&exists) != SQLITE_OK) {
			return SQLITE_IOERR_DELETE;
		}
		if (exists
			&& (!OrderJournalWrites(QString::fromUtf8(path))
				|| !sql::ZeroJournal(path))) {
			return SQLITE_IOERR_DELETE;
		}
	} else if (syncDirectory) {
		auto result = SQLITE_OK;
		const auto synced = WithDirectorySync(QString::fromUtf8(path), [&] {
			result = PlatformVfs->xDelete(PlatformVfs, path, syncDirectory);
			return result == SQLITE_OK;
		});
		return (result == SQLITE_OK && !synced)
			? SQLITE_IOERR_DIR_FSYNC
			: result;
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
	return sql::OpenNoFollow(PlatformVfs, vfs, path, file, flags, outFlags);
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
