#pragma once

#include "td_sqlcipher/sqlite3.h"

#include <QtCore/QByteArray>
#include <memory>

namespace Storage::details::sql {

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
