/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "platform/platform_cli.h"

#include <cstdio>
#include <sys/ioctl.h>
#include <unistd.h>

namespace Platform {

bool AbsolutePackagePath(const QString &path) {
	return path.startsWith('/');
}

bool WriteFormattedCliOutput(CliFormatter format) {
	const auto allowColor = qEnvironmentVariableIsEmpty("NO_COLOR");
	const auto term = qgetenv("TERM");
	const auto colors = qgetenv("COLORTERM");
	auto size = winsize();
	const auto terminal = isatty(STDOUT_FILENO)
		&& term != "dumb"
		&& ioctl(STDOUT_FILENO, TIOCGWINSZ, &size) == 0;
	const auto color = terminal
		&& allowColor
		&& (colors == "truecolor"
			|| colors == "24bit"
			|| term.endsWith("-direct"));
	return WriteCliOutput(format(terminal ? size.ws_col : 0, color), false);
}

bool WriteCliOutput(const QByteArray &text, bool error) {
	const auto stream = error ? stderr : stdout;
	const auto size = size_t(text.size());
	return std::fwrite(text.constData(), 1, size, stream) == size
		&& !std::fflush(stream);
}

} // namespace Platform
