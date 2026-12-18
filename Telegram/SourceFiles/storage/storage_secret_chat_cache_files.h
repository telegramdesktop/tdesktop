#pragma once

#include "base/flat_set.h"

#include <QtCore/QString>
#include <optional>

namespace Storage {

class SecretChatCacheFiles final {
public:
	enum class Result {
		Failed,
		Missing,
		Marked,
	};

	[[nodiscard]] static bool Recover(const QString &path);
	[[nodiscard]] Result prepare(const QString &path, bool create);
	[[nodiscard]] bool remove(const QString &path);
	[[nodiscard]] std::optional<base::flat_set<QString>> sweep(
		const QString &base);

};

} // namespace Storage
