/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/basic_types.h"

namespace Core::Cli {

[[nodiscard]] int RunControl(
	const QString &directory,
	QByteArray request,
	int timeout,
	Fn<int(const QByteArray&)> print);

} // namespace Core::Cli
