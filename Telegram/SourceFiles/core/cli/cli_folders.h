/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include <QtCore/QString>

namespace Core::Cli {

struct Folders;

[[nodiscard]] int PrintFoldersHelp();
[[nodiscard]] int RunFolders(
	const Folders &folders,
	const QString &directory);

} // namespace Core::Cli
