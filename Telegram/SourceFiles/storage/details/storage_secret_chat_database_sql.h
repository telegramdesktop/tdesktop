#pragma once

#include "td_sqlcipher/sqlite3.h"

#include <QtCore/QByteArray>
#include <algorithm>
#include <memory>

namespace Storage::details::sql {

[[nodiscard]] bool ZeroJournal(const char *path);

[[nodiscard]] int OpenNoFollow(
	tdesktop_sqlite3_vfs *platform,
	tdesktop_sqlite3_vfs *vfs,
	const char *path,
	tdesktop_sqlite3_file *file,
	int flags,
	int *outFlags);

template <typename WriteAt, typename Sync>
[[nodiscard]] bool ZeroJournalRange(
		tdesktop_sqlite3_int64 size,
		const WriteAt &writeAt,
		const Sync &sync) {
	static const char zeros[65536] = {};
	if (size <= 0) {
		return true;
	}
	const auto header = int(
		std::min<tdesktop_sqlite3_int64>(size, 512));
	if (!writeAt(0, zeros, header) || !sync()) {
		return false;
	}
	for (auto offset = tdesktop_sqlite3_int64(header); offset != size;) {
		const auto remaining = size - offset;
		const auto chunk = int(
			std::min<tdesktop_sqlite3_int64>(remaining, sizeof(zeros)));
		if (!writeAt(offset, zeros, chunk)) {
			return false;
		}
		offset += chunk;
	}
	return (size == header) || sync();
}

using Statement = std::unique_ptr<
	tdesktop_sqlite3_stmt,
	decltype(&tdesktop_sqlite3_finalize)>;

[[nodiscard]] inline Statement Prepare(
	tdesktop_sqlite3 *handle,
	const char *sql) {
	auto statement = (tdesktop_sqlite3_stmt*)nullptr;
	tdesktop_sqlite3_prepare_v2(handle, sql, -1, &statement, nullptr);
	return Statement(statement, &tdesktop_sqlite3_finalize);
}

[[nodiscard]] inline QByteArray Blob(const Statement &statement, int column) {
	const auto data = tdesktop_sqlite3_column_blob(statement.get(), column);
	const auto size = tdesktop_sqlite3_column_bytes(statement.get(), column);
	return QByteArray(static_cast<const char*>(data), size);
}

[[nodiscard]] inline bool Execute(tdesktop_sqlite3 *handle, const char *sql) {
	return tdesktop_sqlite3_exec(
		handle,
		sql,
		nullptr,
		nullptr,
		nullptr) == SQLITE_OK;
}

} // namespace Storage::details::sql
