/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "core/cli/cli_parser.h"

#include <QtCore/QUrl>

namespace Core::Cli {

struct Activation {
	QList<QUrl> urls;
	bool settings = false;
};

[[nodiscard]] std::variant<Activation, ParseError> ResolveActivation(
	const Action &action,
	const QString &initialDirectory);

} // namespace Core::Cli
