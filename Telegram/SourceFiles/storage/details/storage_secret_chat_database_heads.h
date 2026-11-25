#pragma once

struct tdesktop_sqlite3;

namespace Storage::details {

[[nodiscard]] bool RegisterHeadFunction(tdesktop_sqlite3 *handle);
[[nodiscard]] bool CreateHeadIndexes(tdesktop_sqlite3 *handle);

} // namespace Storage::details
