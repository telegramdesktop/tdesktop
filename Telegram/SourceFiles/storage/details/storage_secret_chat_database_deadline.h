#pragma once

struct tdesktop_sqlite3;

namespace Storage::details {

[[nodiscard]] bool RegisterDeadlineFunction(tdesktop_sqlite3 *handle);

} // namespace Storage::details
