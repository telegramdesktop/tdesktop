/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "core/cli/cli_output.h"

#include "base/basic_types.h"
#include "core/cli/cli_parser.h"
#include "core/version.h"
#include "platform/platform_cli.h"

namespace Core::Cli {
namespace {

[[nodiscard]] int Print(const QByteArray &text, int code) {
	if (!Platform::WriteCliOutput(text, code != 0)) {
		return code ? code : 1;
	}
	return code;
}

} // namespace

int PrintHelp() {
	return Print(HelpText().toUtf8(), 0);
}

int PrintVersion() {
	auto text = AppName.utf8() + ' ' + AppVersionStr;
	if (AppAlphaVersion) {
		text += " alpha " + QByteArray::number(AppAlphaVersion);
	} else if (AppBetaVersion) {
		text += " beta";
	}
	return Print(text + '\n', 0);
}

int PrintError(ParseError error) {
	// The Windows updater reserves 2 for an installation already in progress.
	const auto code = (error.error == Error::InvalidInstall) ? 1 : 2;
	return Print(ErrorText(error).toUtf8(), code);
}

int PrintFailure(const QString &message) {
	return Print(message.toUtf8() + '\n', 1);
}

} // namespace Core::Cli
