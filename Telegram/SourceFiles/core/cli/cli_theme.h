/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include <QtCore/QString>

namespace Core::Cli {

struct Theme;

[[nodiscard]] int RunTheme(
	const Theme &theme,
	const QString &directory,
	const QString &initialDirectory);

} // namespace Core::Cli
