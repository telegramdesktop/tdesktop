#pragma once

#include <QtCore/QByteArray>

struct tdesktop_sqlite3;

namespace Storage::details {

[[nodiscard]] bool InstallContentTriggers(
	tdesktop_sqlite3 *handle,
	bool hasSearch);
[[nodiscard]] bool FoldSearchText(
	tdesktop_sqlite3 *handle,
	qint64 rowid,
	const QByteArray &text);

} // namespace Storage::details
