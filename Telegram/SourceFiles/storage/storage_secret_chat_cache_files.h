#pragma once

#include <QtCore/QString>

namespace Storage {

class SecretChatCacheFiles final {
public:
	enum class Result {
		Failed,
		Missing,
		Marked,
	};

	[[nodiscard]] static bool Present(const QString &path);
	[[nodiscard]] Result prepare(const QString &path, bool create);
	[[nodiscard]] bool remove(const QString &path);
	void sweep(const QString &base);

};

} // namespace Storage
