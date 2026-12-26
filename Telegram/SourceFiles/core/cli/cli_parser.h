/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include <QtCore/QStringList>

#include <optional>
#include <variant>

namespace Core::Cli {

inline constexpr auto kMaxArgumentLength = 8192;

// Passed to the instance relaunched from its original location after an
// App Translocation fix, so a relaunch that is still translocated stops
// instead of trying again.
inline constexpr auto kUntranslocatedArgument = "-untranslocated";

struct StartupOptions {
	QString workingDirectory;
	QString dataKey;
	std::optional<int> scale;
	bool debug = false;
	bool noLogFile = false;
	bool testAgent = false;
	bool autoStart = false;
	bool startInTray = false;
	bool noUpdate = false;
	bool untranslocated = false;
};

struct Show {};
struct ShowSettings {};
struct Quit {};
struct CheckForUpdates {
	bool json = false;
};
struct Theme {
	enum class Operation {
		Show,
		Apply,
		Reset,
	};
	Operation operation = Operation::Show;
	QString path;
	bool json = false;
};
struct Notifications {
	enum class Operation {
		Show,
		Enable,
		Disable,
		Toggle,
	};
	Operation operation = Operation::Show;
	bool json = false;
};
struct Proxy {
	QString command;
	QString argument;
	bool json = false;
};
struct Folders {
	QStringList args;
	QString account;
	bool full = false;
	bool json = false;
};
struct Cleanup {};
struct FixPrevious {};
struct Open {
	QStringList targets;
};

using Action = std::variant<
	Show,
	ShowSettings,
	Quit,
	CheckForUpdates,
	Theme,
	Notifications,
	Proxy,
	Folders,
	Cleanup,
	FixPrevious,
	Open>;

struct Launch {
	StartupOptions options;
	Action action;
};

enum class Help {
	General,
	Proxy,
	Folders,
	Theme,
	Notifications,
};
struct Version {};
struct InstallUpdate {
	QString package;
	bool beta = false;
};
struct WebviewHelper {
	QString socket;
};

enum class Error {
	UnknownOption,
	MissingValue,
	UnexpectedValue,
	DuplicateOption,
	InvalidKey,
	InvalidScale,
	InvalidTarget,
	MixedTargets,
	TooLong,
	Conflict,
	BackgroundConflict,
	InvalidInstall,
	InvalidHelper,
	InvalidProxy,
	InvalidFolders,
	InvalidTheme,
	InvalidThemePath,
	InvalidNotifications,
};

struct ParseError {
	Error error = Error::UnknownOption;
	qsizetype argument = 0;
};

using ParseResult = std::variant<
	Launch,
	Help,
	Version,
	InstallUpdate,
	WebviewHelper,
	ParseError>;

[[nodiscard]] ParseResult ParseArguments(const QStringList &arguments);
[[nodiscard]] QString ErrorText(ParseError error);
[[nodiscard]] QString LogSummary(const Launch &launch);

} // namespace Core::Cli
