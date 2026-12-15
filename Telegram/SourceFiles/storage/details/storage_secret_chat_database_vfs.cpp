#include "storage/details/storage_secret_chat_database_vfs.h"

#include "storage/details/storage_secret_chat_database_sql.h"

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
			|| (exists && !sql::ZeroJournal(path))) {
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
