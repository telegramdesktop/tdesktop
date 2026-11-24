#pragma once

#include <QtCore/QString>

namespace SecretChats::Search {

[[nodiscard]] QString Fold(const QString &text);
[[nodiscard]] bool Matches(const QString &text, const QString &query);

} // namespace SecretChats::Search
