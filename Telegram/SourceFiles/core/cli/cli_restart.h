/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include <QtCore/QStringList>

namespace Core::Cli {

struct Activation;
struct Launch;
struct StartupOptions;

enum class RestartTarget {
	Application,
	MacUpdater,
	WindowsUpdater,
};

struct Restart {
	RestartTarget target = RestartTarget::Application;
	QString workingDirectory;
	bool debug = false;
	bool noUpdate = false;
	bool settings = false;
};

[[nodiscard]] QStringList RestartArguments(
	const StartupOptions &options,
	const Restart &restart);

[[nodiscard]] QStringList UntranslocatedArguments(
	const Launch &launch,
	const Activation &activation);

} // namespace Core::Cli
