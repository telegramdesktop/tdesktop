/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "core/cli/cli_theme.h"

#include "base/basic_types.h"
#include "core/cli/cli_output.h"
#include "core/cli/cli_parser.h"
#include "core/control/cli_control.h"
#include "core/control/external_control.h"
#include "platform/platform_cli.h"

#include <QtCore/QDir>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>

#include <algorithm>

namespace Core::Cli {
namespace {

using Operation = Theme::Operation;

[[nodiscard]] bool HasControlChars(const QString &text) {
	return std::ranges::any_of(text, [](QChar ch) {
		return ch.category() == QChar::Other_Control;
	});
}

[[nodiscard]] int PrintTheme(const Theme &theme, const QByteArray &data) {
	const auto result = QJsonDocument::fromJson(data).object();
	const auto ok = result.value("ok");
	const auto value = result.value(ok.toBool() ? "path" : "error");
	const auto text = value.toString();
	if (!ok.isBool()
		|| !value.isString()
		|| (text.isEmpty()
			&& (!ok.toBool() || theme.operation == Operation::Apply))
		|| HasControlChars(text)) {
		return PrintFailure(u"Invalid theme response."_q);
	}
	const auto output = theme.json
		? QJsonDocument(result).toJson(QJsonDocument::Compact)
		: text.isEmpty() ? QByteArray("default") : text.toUtf8();
	const auto written = Platform::WriteCliOutput(
		output + '\n',
		!ok.toBool());
	return (written && ok.toBool()) ? 0 : 1;
}

} // namespace

int RunTheme(
		const Theme &theme,
		const QString &directory,
		const QString &initialDirectory) {
	constexpr auto kTimeout = 10000;
	auto request = QByteArray("CTRL:theme");
	if (theme.operation == Operation::Apply) {
		const auto file = QDir::fromNativeSeparators(theme.path);
		const auto path = QDir(initialDirectory).absoluteFilePath(file);
		if (path.size() > kMaxArgumentLength) {
			return PrintError({ Error::TooLong });
		} else if (file.startsWith(':')
			|| file.contains(u"://"_q)
			|| path.startsWith(u"//"_q)
			|| HasControlChars(path)
			|| !path.isValidUtf16()
			|| !HasThemeExtension(path)) {
			return PrintError({ Error::InvalidThemePath });
		}
		request += "-apply:" + path.toUtf8().toBase64();
	} else if (theme.operation == Operation::Reset) {
		request += "-reset";
	}
	const auto print = [&](const QByteArray &data) {
		return PrintTheme(theme, data);
	};
	return RunControl(directory, request, kTimeout, print);
}

} // namespace Core::Cli
