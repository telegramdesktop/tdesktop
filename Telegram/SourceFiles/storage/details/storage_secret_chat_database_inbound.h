#pragma once

struct tdesktop_sqlite3;

namespace Storage::details {

[[nodiscard]] bool CreateInboundQueue(tdesktop_sqlite3 *handle);
[[nodiscard]] bool MigrateInboundQueue(tdesktop_sqlite3 *handle);

} // namespace Storage::details
