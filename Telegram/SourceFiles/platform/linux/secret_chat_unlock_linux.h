#pragma once

#include "base/basic_types.h"

namespace Storage::details {

[[nodiscard]] QString SecretChatUnlockPrompt(
	const QString &basePath,
	bool creating);

void ShowSecretChatPrompt(
	const QString &path,
	Fn<void(bool)> done);

} // namespace Storage::details
