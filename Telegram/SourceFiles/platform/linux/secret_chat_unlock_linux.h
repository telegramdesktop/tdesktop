#pragma once

#include "base/basic_types.h"

namespace Storage::details {

[[nodiscard]] bool PromptSecretChatUnlock(
	const QString &basePath,
	bool creating,
	Fn<void(bool)> done);

void ShowSecretChatPrompt(
	const QString &service,
	const QString &path,
	Fn<void(bool)> done);

} // namespace Storage::details
