/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "core/cli/cli_parser.h"

#include <iterator>

namespace Core::Cli {

enum class Key {
	Help,
	Version,
	WorkDir,
	DataKey,
	Scale,
	Debug,
	NoLogFile,
	AutoStart,
	StartInTray,
	NoUpdate,
	Settings,
	Quit,
	CheckForUpdates,
	Theme,
	Notifications,
	Proxy,
	Folders,
	Account,
	Full,
	Json,
	TestAgent,
	Untranslocated,
	FixPrevious,
	Cleanup,
	LegacyMany,
	Separator,
	InstallUpdate,
	WebviewHelper,
	Finder,
	Count,
	Unknown,
};

enum class Rule {
	Alone,
	Value,
	Flag,
	Background,
	Action,
	Maintenance,
	Separator,
	Command,
	IgnoredPrefix,
};

struct Option {
	Key key = Key::Unknown;
	Rule rule = Rule::Flag;
	const char *name = nullptr;
	const char *alias = nullptr;
	const char *value = nullptr;
	const char *description = nullptr;
	const char *modifier = nullptr;

	[[nodiscard]] constexpr bool isAction() const {
		return rule == Rule::Action || rule == Rule::Maintenance;
	}
};

inline constexpr Option kOptions[] = {
	{ Key::Help, Rule::Alone, "--help", "-h", nullptr,
		"Show help" },
	{ Key::Version, Rule::Alone, "--version", "-v", nullptr,
		"Show version information" },
	{ Key::WorkDir, Rule::Value, "--workdir", "-workdir", "DIR",
		"Use a custom data directory" },
	{ Key::DataKey, Rule::Value, "--key", "-key", "NAME",
		"Use a custom data file name" },
	{ Key::Scale, Rule::Value, "--scale", "-scale", "PERCENT",
		"Set interface scale (%1–%2%)" },
	{ Key::Debug, Rule::Flag, "--debug", "-debug", nullptr,
		"Enable debug logging" },
	{ Key::NoLogFile, Rule::Flag, "--no-log-file", nullptr, nullptr,
		"Disable log.txt and startup logs" },
	{ Key::AutoStart, Rule::Background, "--autostart", "-autostart", nullptr,
		"Treat this as a login launch" },
	{ Key::StartInTray, Rule::Background, "--start-in-tray", "-startintray",
		nullptr, "Start minimized" },
	{ Key::NoUpdate, Rule::Flag, "--no-update", "-noupdate", nullptr,
		"Skip update installation at startup" },
	{ Key::Settings, Rule::Action, "--settings", "-tosettings", nullptr,
		"Open settings" },
	{ Key::Quit, Rule::Maintenance, "--quit", "-quit", nullptr,
		"Quit the running instance" },
	{ Key::CheckForUpdates, Rule::Maintenance, "--check-for-updates", nullptr,
		nullptr, "Check for updates in the running instance" },
	{ Key::Theme, Rule::Maintenance, "--theme", nullptr, "[ACTION]",
		"Manage desktop themes" },
	{ Key::Notifications, Rule::Maintenance, "--notifications", nullptr,
		"[ACTION]", "Manage desktop notifications" },
	{ Key::Proxy, Rule::Maintenance, "--proxy", nullptr, "ACTION",
		"Manage proxies in the running instance" },
	{ Key::Folders, Rule::Maintenance, "--folders", nullptr, "ACTION",
		"Manage chat folders (see --folders --help)" },
	{ Key::Account, Rule::Value, "--account", nullptr, "ID",
		"Select a folder account" },
	{ Key::Full, Rule::Flag, "--full", nullptr, nullptr,
		"Include chat IDs and title entities in folder lists" },
	{ Key::Json, Rule::Flag, "--json", nullptr, nullptr,
		"Print the response as JSON" },
	{ Key::TestAgent, Rule::Flag, "-testagent" },
	{ Key::Untranslocated, Rule::Flag, kUntranslocatedArgument },
	{ Key::FixPrevious, Rule::Maintenance, "-fixprevious" },
	{ Key::Cleanup, Rule::Maintenance, "-cleanup" },
	{ Key::LegacyMany, Rule::Flag, "-many" },
	{ Key::Separator, Rule::Separator, "--", "-sendpath" },
	{ Key::InstallUpdate, Rule::Command, "-installupdate", nullptr,
		"<absolute-package-path>", nullptr, "-beta" },
	{ Key::WebviewHelper, Rule::Command, "-webviewhelper", nullptr,
		"<socket>" },
	{ Key::Finder, Rule::IgnoredPrefix, "-psn_" },
};

static_assert(std::size(kOptions) == int(Key::Count));
static_assert([] {
	auto index = 0;
	for (const auto &option : kOptions) {
		if (int(option.key) != index++) {
			return false;
		}
	}
	return true;
}());

[[nodiscard]] inline QString OptionName(Key key) {
	return QString::fromLatin1(kOptions[int(key)].name);
}

[[nodiscard]] inline QString RestartName(Key key) {
	const auto &option = kOptions[int(key)];
	return QString::fromLatin1(option.alias ? option.alias : option.name);
}

} // namespace Core::Cli
