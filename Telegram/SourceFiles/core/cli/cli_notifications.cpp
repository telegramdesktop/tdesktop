/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "core/cli/cli_notifications.h"

#include "base/basic_types.h"
#include "core/cli/cli_output.h"
#include "core/cli/cli_parser.h"
#include "core/control/cli_control.h"
#include "platform/platform_cli.h"

#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>

namespace Core::Cli {
namespace {

using Operation = Notifications::Operation;

[[nodiscard]] QByteArray Request(Operation operation) {
	switch (operation) {
	case Operation::Show: return "CTRL:notifications";
	case Operation::Enable: return "CTRL:notifications-enable";
	case Operation::Disable: return "CTRL:notifications-disable";
	case Operation::Toggle: return "CTRL:notifications-toggle";
	}
	Unexpected("Invalid notifications action.");
}

[[nodiscard]] int PrintNotifications(
		const Notifications &notifications,
		const QByteArray &data) {
	const auto result = QJsonDocument::fromJson(data).object();
	const auto ok = result.value("ok");
	const auto error = result.value("error").toString();
	const auto enabled = result.value("enabled");
	const auto changed = result.value("changed");
	const auto operation = notifications.operation;
	const auto valid = ok.toBool()
		? (enabled.isBool()
			&& changed.isBool()
			&& result.value("sound").isBool()
			&& result.value("flash").isBool()
			&& (operation != Operation::Show || !changed.toBool())
			&& (operation != Operation::Toggle || changed.toBool())
			&& (operation != Operation::Enable || enabled.toBool())
			&& (operation != Operation::Disable || !enabled.toBool()))
		: !error.isEmpty();
	if (!ok.isBool() || !valid) {
		return PrintFailure(u"Invalid notifications response."_q);
	}
	const auto state = enabled.toBool() ? "enabled" : "disabled";
	const auto output = notifications.json
		? QJsonDocument(result).toJson(QJsonDocument::Compact)
		: ok.toBool() ? QByteArray(state) : error.toUtf8();
	const auto written = Platform::WriteCliOutput(
		output + '\n',
		!ok.toBool());
	return (written && ok.toBool()) ? 0 : 1;
}

} // namespace

int RunNotifications(
		const Notifications &notifications,
		const QString &directory) {
	constexpr auto kTimeout = 10000;
	const auto print = [&](const QByteArray &data) {
		return PrintNotifications(notifications, data);
	};
	return RunControl(
		directory,
		Request(notifications.operation),
		kTimeout,
		print);
}

} // namespace Core::Cli
