#include "storage/details/storage_secret_chat_database_sql.h"

#include "storage/details/storage_secret_chat_file.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace Storage::details::sql {

bool ZeroJournal(const char *path) {
	const auto descriptor = ::open(path, O_RDWR | O_NOFOLLOW);
	if (descriptor == -1) {
		return false;
	}
	const auto close = gsl::finally([&] { ::close(descriptor); });
	struct stat info;
	if (::fstat(descriptor, &info) != 0 || !S_ISREG(info.st_mode)) {
		return false;
	}
	const auto size = tdesktop_sqlite3_int64(info.st_size);
	const auto writeAt = [&](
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
	};
	const auto sync = [&] {
		return SyncDescriptorToDisk(descriptor, SyncMode::Barrier);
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
	return platform->xOpen(vfs, path, file, flags, outFlags);
}

} // namespace Storage::details::sql
