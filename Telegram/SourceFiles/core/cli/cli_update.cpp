/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "core/cli/cli_update.h"

#include "base/basic_types.h"
#include "core/cli/cli_output.h"
#include "core/cli/cli_parser.h"
#include "core/control/cli_control.h"
#include "platform/platform_cli.h"

#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>

namespace Core::Cli {

int RunUpdateCheck(const CheckForUpdates &update, const QString &directory) {
	constexpr auto kTimeout = 15000;
	const auto print = [&](const QByteArray &data) {
		const auto result = QJsonDocument::fromJson(data).object();
		const auto ok = result.value("ok");
		const auto text = result.value(ok.toBool() ? "state" : "error")
			.toString();
		if (!ok.isBool()
			|| text.isEmpty()
			|| (ok.toBool()
				&& text != u"ready"_q
				&& text != u"up-to-date"_q
				&& text != u"downloading"_q)) {
			return PrintFailure(u"Invalid update response."_q);
		}
		const auto output = update.json ? data : text.toUtf8();
		const auto written = Platform::WriteCliOutput(
			output + '\n',
			!ok.toBool());
		return (written && ok.toBool()) ? 0 : 1;
	};
	return RunControl(directory, "CTRL:update-check", kTimeout, print);
}

} // namespace Core::Cli
