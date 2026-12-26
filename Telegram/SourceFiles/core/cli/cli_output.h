/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include <QtCore/QString>

namespace Core::Cli {

enum class Help;
struct ParseError;

[[nodiscard]] int PrintHelp(Help topic);
[[nodiscard]] int PrintVersion();
[[nodiscard]] int PrintError(ParseError error);
[[nodiscard]] int PrintFailure(const QString &message);

} // namespace Core::Cli
