#pragma once

#include <QtCore/QString>

namespace Storage {

[[nodiscard]] bool RemoveSecretChatStoreFiles(
	const QString &path,
	bool keepMaster);

} // namespace Storage
