/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "platform/platform_cli.h"

#include <cstdio>

namespace Platform {

bool AbsolutePackagePath(const QString &path) {
	return path.startsWith('/');
}

bool WriteCliOutput(const QByteArray &text, bool error) {
	const auto stream = error ? stderr : stdout;
	const auto size = size_t(text.size());
	return std::fwrite(text.constData(), 1, size, stream) == size
		&& !std::fflush(stream);
}

} // namespace Platform
