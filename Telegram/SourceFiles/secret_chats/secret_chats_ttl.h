#pragma once

namespace SecretChats {

struct HistoryRecord;

[[nodiscard]] bool RecordAlive(const HistoryRecord &record);

} // namespace SecretChats
