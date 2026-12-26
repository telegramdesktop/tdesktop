/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "core/cli/cli_parser.h"

#include "base/basic_types.h"
#include "core/cli/cli_options.h"
#include "platform/platform_cli.h"
#include "ui/style/style_core_scale.h"

#include <algorithm>
#include <bitset>

namespace Core::Cli {
namespace {

[[nodiscard]] const Option *FindOption(QStringView name) {
	for (const auto &option : kOptions) {
		if (name == QLatin1String(option.name)
			|| (option.alias && name == QLatin1String(option.alias))
			|| (option.rule == Rule::IgnoredPrefix
				&& name.startsWith(QLatin1String(option.name)))) {
			return &option;
		}
	}
	return nullptr;
}

[[nodiscard]] std::optional<Error> SetValue(
		StartupOptions &options,
		Key key,
		const QString &value) {
	if (key == Key::WorkDir) {
		options.workingDirectory = value;
	} else if (key == Key::DataKey) {
		const auto valid = [](QChar ch) {
			return (ch >= 'a' && ch <= 'z')
				|| (ch >= 'A' && ch <= 'Z')
				|| (ch >= '0' && ch <= '9')
				|| ch == '-'
				|| ch == '_';
		};
		if (!std::all_of(value.begin(), value.end(), valid)) {
			return Error::InvalidKey;
		}
		options.dataKey = value.toLower();
	} else {
		const auto digit = [](QChar ch) { return ch >= '0' && ch <= '9'; };
		const auto scale = value.toInt();
		if (scale < style::kScaleMin
			|| scale > style::kScaleMax
			|| !std::all_of(value.begin(), value.end(), digit)) {
			return Error::InvalidScale;
		}
		options.scale = scale;
	}
	return std::nullopt;
}

[[nodiscard]] QString CommandUsage(Key key) {
	const auto &option = kOptions[int(key)];
	auto result = u"Usage: %1 %2"_q
		.arg(OptionName(key))
		.arg(QString::fromLatin1(option.value));
	if (option.modifier) {
		result += u" [%1]"_q.arg(QString::fromLatin1(option.modifier));
	}
	return result;
}

[[nodiscard]] QString Explanation(Error error) {
	switch (error) {
	case Error::UnknownOption:
		return u"Unknown option. Use %1 before names starting with '-'."_q
			.arg(OptionName(Key::Separator));
	case Error::MissingValue: return u"Expected a non-empty option value."_q;
	case Error::UnexpectedValue: return u"This flag takes no value."_q;
	case Error::DuplicateOption: return u"Option specified more than once."_q;
	case Error::InvalidKey:
		return u"Use only ASCII letters, digits, '-' and '_' in a key."_q;
	case Error::InvalidScale:
		return u"Expected a scale between %1 and %2."_q
			.arg(style::kScaleMin)
			.arg(style::kScaleMax);
	case Error::InvalidTarget: return u"Expected a file or URL."_q;
	case Error::MixedTargets:
		return u"Open local files and external URLs separately."_q;
	case Error::TooLong:
		return u"Argument or encoded URL exceeds %1 characters."_q.arg(
			kMaxArgumentLength);
	case Error::Conflict:
		return u"Run actions separately from files, URLs and each other."_q;
	case Error::BackgroundConflict:
		return u"Run this action without --autostart or --start-in-tray."_q;
	case Error::InvalidInstall: return CommandUsage(Key::InstallUpdate);
	case Error::InvalidFolders:
		return u"Invalid folder arguments."_q;
	case Error::InvalidProxy:
		return u"Invalid proxy action or argument."_q;
	case Error::InvalidNotifications:
		return u"Invalid notifications action."_q;
	case Error::InvalidTheme:
		return u"Invalid theme action or argument."_q;
	case Error::InvalidThemePath:
		return u"Use a local .tdesktop-theme or .tdesktop-palette file."_q;
	case Error::InvalidHelper: return CommandUsage(Key::WebviewHelper);
	}
	Unexpected("Invalid CLI error.");
}

[[nodiscard]] std::optional<Theme> ParseTheme(
		const QStringList &arguments,
		qsizetype &i) {
	const auto verb = arguments[++i];
	if (verb == u"reset"_q) {
		return Theme{ Theme::Operation::Reset };
	} else if (verb != u"apply"_q || i + 1 == arguments.size()) {
		return std::nullopt;
	}
	const auto &path = arguments[++i];
	if (path.isEmpty()
		|| path.startsWith('-')
		|| path.size() > kMaxArgumentLength) {
		return std::nullopt;
	}
	return Theme{ Theme::Operation::Apply, path };
}

[[nodiscard]] std::optional<Notifications> ParseNotifications(
		const QString &verb) {
	using Operation = Notifications::Operation;
	if (verb == u"enable"_q) {
		return Notifications{ Operation::Enable };
	} else if (verb == u"disable"_q) {
		return Notifications{ Operation::Disable };
	} else if (verb == u"toggle"_q) {
		return Notifications{ Operation::Toggle };
	}
	return std::nullopt;
}

[[nodiscard]] std::optional<Proxy> ParseProxy(
		const QStringList &arguments,
		qsizetype &i) {
	const auto verb = arguments.value(++i);
	if (verb == u"list"_q) {
		return Proxy{ u"proxies"_q };
	}
	if (verb == u"check"_q) {
		auto result = Proxy{ u"proxy-check"_q };
		const auto value = arguments.value(i + 1);
		if (i + 1 < arguments.size() && !value.startsWith('-')) {
			auto ok = false;
			const auto id = value.toInt(&ok);
			if (value != u"all"_q
				&& (!ok || id < 0 || QString::number(id) != value)) {
				return std::nullopt;
			}
			result.argument = value;
			++i;
		}
		return result;
	}
	const auto takesValue = (verb == u"add"_q)
		|| (verb == u"remove"_q)
		|| (verb == u"use"_q);
	if (!takesValue
		&& verb != u"status"_q
		&& verb != u"next"_q
		&& verb != u"toggle"_q
		&& verb != u"enable"_q
		&& verb != u"disable"_q
		&& verb != u"system"_q) {
		return std::nullopt;
	}
	auto result = Proxy{ u"proxy-"_q + verb };
	if (takesValue) {
		result.argument = arguments.value(++i);
		if (result.argument.isEmpty()
			|| result.argument.size() > kMaxArgumentLength
			|| (result.argument.startsWith('-')
				&& result.argument != u"-"_q)) {
			return std::nullopt;
		}
	}
	return result;
}

[[nodiscard]] ParseResult ParseCommand(
		const Option &option,
		const QStringList &arguments) {
	const auto value = arguments.value(1);
	if (option.key == Key::WebviewHelper) {
		if (arguments.size() != 2
			|| value.isEmpty()
			|| value.startsWith('-')) {
			return ParseError{ Error::InvalidHelper, 1 };
		}
		return WebviewHelper{ value };
	}
	const auto beta = arguments.size() == 3
		&& arguments[2] == QLatin1String(option.modifier);
	if ((!beta && arguments.size() != 2)
		|| !Platform::AbsolutePackagePath(value)
		|| value.contains(QChar(0))) {
		return ParseError{ Error::InvalidInstall, 1 };
	}
	return InstallUpdate{ value, beta };
}

} // namespace

ParseResult ParseArguments(const QStringList &arguments) {
	auto help = false;
	auto topic = Help::General;
	for (const auto &argument : arguments) {
		if (argument == u"--"_q || argument == u"-sendpath"_q) {
			break;
		} else if (argument == u"--help"_q || argument == u"-h"_q) {
			help = true;
		} else if (argument == u"--folders"_q) {
			topic = Help::Folders;
		} else if (argument == u"--proxy"_q) {
			topic = Help::Proxy;
		} else if (argument == u"--theme"_q) {
			topic = Help::Theme;
		} else if (argument == u"--notifications"_q) {
			topic = Help::Notifications;
		}
	}
	if (help && topic != Help::General) {
		return topic;
	}
	auto folders = Folders();
	auto result = Launch();
	auto &options = result.options;
	auto targets = QStringList();
	auto seen = std::bitset<int(Key::Count)>();
	const auto has = [&](Key key) { return seen.test(int(key)); };
	auto action = Key::Unknown;
	for (auto i = qsizetype(0); i < arguments.size(); ++i) {
		const auto &argument = arguments[i];
		const auto index = i + 1;
		if (has(Key::Separator) || !argument.startsWith('-')) {
			if (argument.isEmpty()) {
				return ParseError{ Error::InvalidTarget, index };
			} else if (argument.size() > kMaxArgumentLength) {
				return ParseError{ Error::TooLong, index };
			} else if (action != Key::Unknown) {
				return ParseError{ Error::Conflict, index };
			}
			targets.push_back(argument);
			continue;
		}
		const auto equal = argument.indexOf('=');
		const auto attached = (equal >= 0);
		const auto name = QStringView(argument).left(
			attached ? equal : argument.size());
		const auto option = FindOption(name);
		const auto following = index < arguments.size()
			&& !arguments[index].startsWith('-');
#ifdef Q_OS_MACOS
		if (!option
			&& !attached
			&& following
			&& (name.startsWith(u"-NS") || name.startsWith(u"-Apple"))) {
			++i;
			continue;
		}
#endif // Q_OS_MACOS
		if (!option || !Platform::CliOptionAvailable(*option)) {
			return ParseError{ Error::UnknownOption, index };
		}
		const auto key = option->key;
		const auto first = seen.none() && targets.isEmpty();
		if (option->isAction()) {
			if (action != Key::Unknown || !targets.isEmpty()) {
				return ParseError{ Error::Conflict, index };
			}
			action = key;
		}
		switch (option->rule) {
		case Rule::IgnoredPrefix: continue;
		case Rule::Command:
			if (attached || !first) {
				return ParseError{ Error::UnknownOption, index };
			}
			return ParseCommand(*option, arguments);
		case Rule::Separator:
			if (attached) {
				return ParseError{ Error::UnknownOption, index };
			}
			break;
		case Rule::Value: {
			if (!attached && !following) {
				return ParseError{ Error::MissingValue, index };
			}
			const auto value = attached
				? argument.mid(equal + 1)
				: arguments[++i];
			if (value.isEmpty()) {
				return ParseError{ Error::MissingValue, index };
			} else if (value.size() > kMaxArgumentLength) {
				return ParseError{ Error::TooLong, index };
			} else if (has(key)) {
				return ParseError{ Error::DuplicateOption, index };
			} else if (key == Key::Account) {
				folders.account = value;
			} else if (const auto error = SetValue(options, key, value)) {
				return ParseError{ *error, index };
			}
		} break;
		default:
			if (attached) {
				return ParseError{ Error::UnexpectedValue, index };
			} else if (option->rule == Rule::Alone) {
				if (!first || index != arguments.size()) {
					return ParseError{ Error::Conflict, index };
				}
				return (key == Key::Help)
					? ParseResult(Help::General)
					: ParseResult(Version());
			} else if (option->isAction()) {
				if (key == Key::Theme) {
					auto theme = following
						? ParseTheme(arguments, i)
						: Theme();
					if (!theme) {
						return ParseError{ Error::InvalidTheme, index };
					}
					result.action = std::move(*theme);
				} else if (key == Key::Notifications) {
					auto notifications = following
						? ParseNotifications(arguments[++i])
						: Notifications();
					if (!notifications) {
						return ParseError{
							Error::InvalidNotifications,
							index,
						};
					}
					result.action = *notifications;
				} else if (key == Key::Folders) {
					while (i + 1 < arguments.size()
						&& (!arguments[i + 1].startsWith('-')
							|| arguments[i + 1] == u"-"_q)) {
						folders.args.push_back(arguments[++i]);
					}
					if (folders.args.empty()) {
						return Help::Folders;
					}
				} else if (key == Key::Proxy) {
					if (index == arguments.size()) {
						return Help::Proxy;
					}
					auto proxy = ParseProxy(arguments, i);
					if (!proxy) {
						return ParseError{ Error::InvalidProxy, index };
					}
					result.action = std::move(*proxy);
				}
			}
			break;
		}
		seen.set(int(key));
	}
	const auto control = (action == Key::Theme)
		|| (action == Key::Notifications)
		|| (action == Key::Proxy)
		|| (action == Key::CheckForUpdates);
	if (action != Key::Folders
		&& (has(Key::Account)
			|| has(Key::Full)
			|| (has(Key::Json) && !control))) {
		return ParseError{ Error::Conflict };
	}
	options.testAgent = has(Key::TestAgent);
	options.debug = has(Key::Debug) || options.testAgent;
	options.noLogFile = has(Key::NoLogFile);
	options.autoStart = has(Key::AutoStart);
	options.startInTray = has(Key::StartInTray);
	options.noUpdate = has(Key::NoUpdate);
	options.untranslocated = has(Key::Untranslocated);
	if (!targets.isEmpty()) {
		result.action = Open{ std::move(targets) };
	} else if (action == Key::Settings) {
		result.action = ShowSettings();
	} else if (action != Key::Unknown) {
		if (options.autoStart || options.startInTray) {
			return ParseError{ Error::BackgroundConflict };
		} else if (action == Key::Folders) {
			folders.json = has(Key::Json);
			folders.full = has(Key::Full);
			for (const auto key : {
					Key::Folders,
					Key::Account,
					Key::Full,
					Key::Json,
					Key::WorkDir,
				}) {
				seen.reset(int(key));
			}
			if (seen.any()) {
				return ParseError{ Error::InvalidFolders };
			}
			result.action = std::move(folders);
		} else if (control) {
			if (action == Key::Theme) {
				std::get<Theme>(result.action).json = has(Key::Json);
			} else if (action == Key::Notifications) {
				std::get<Notifications>(result.action).json = has(Key::Json);
			} else if (action == Key::Proxy) {
				std::get<Proxy>(result.action).json = has(Key::Json);
			} else {
				result.action = CheckForUpdates{ .json = has(Key::Json) };
			}
			seen.reset(int(action));
			seen.reset(int(Key::WorkDir));
			seen.reset(int(Key::Json));
			if (seen.any()) {
				return ParseError{ (action == Key::Proxy)
					? Error::InvalidProxy
					: Error::Conflict };
			}
		} else if (action == Key::Quit) {
			result.action = Quit();
		} else if (action == Key::Cleanup) {
			result.action = Cleanup();
		} else {
			result.action = FixPrevious();
		}
	}
	return result;
}

QString ErrorText(ParseError error) {
	const auto prefix = error.argument
		? u"Argument %1: "_q.arg(error.argument)
		: QString();
	return prefix
		+ Explanation(error.error)
		+ u" Try %1.\n"_q.arg(
			(error.error == Error::InvalidProxy)
				? u"--proxy --help"_q
				: (error.error == Error::InvalidFolders)
				? u"--folders --help"_q
				: (error.error == Error::InvalidTheme
					|| error.error == Error::InvalidThemePath)
				? u"--theme --help"_q
				: (error.error == Error::InvalidNotifications)
				? u"--notifications --help"_q
				: OptionName(Key::Help));
}

QString LogSummary(const Launch &launch) {
	const auto &options = launch.options;
	auto parts = QStringList();
	if (options.debug) {
		parts << u"debug"_q;
	}
	if (options.noLogFile) {
		parts << u"no-log-file"_q;
	}
	if (options.testAgent) {
		parts << u"testagent"_q;
	}
	if (options.autoStart) {
		parts << u"autostart"_q;
	}
	if (options.startInTray) {
		parts << u"startintray"_q;
	}
	if (options.noUpdate) {
		parts << u"noupdate"_q;
	}
	if (options.scale) {
		parts << u"scale"_q;
	}
	if (!options.workingDirectory.isEmpty()) {
		parts << u"workdir"_q;
	}
	if (!options.dataKey.isEmpty()) {
		parts << u"key"_q;
	}
	const auto &action = launch.action;
	if (const auto open = std::get_if<Open>(&action)) {
		parts << u"open(%1)"_q.arg(open->targets.size());
	} else if (std::holds_alternative<Quit>(action)) {
		parts << u"quit"_q;
	} else if (std::holds_alternative<CheckForUpdates>(action)) {
		parts << u"check-for-updates"_q;
	} else if (std::holds_alternative<Theme>(action)) {
		parts << u"theme"_q;
	} else if (std::holds_alternative<Notifications>(action)) {
		parts << u"notifications"_q;
	} else if (std::holds_alternative<Folders>(action)) {
		parts << u"folders"_q;
	} else if (std::holds_alternative<Proxy>(action)) {
		parts << u"proxy"_q;
	} else if (std::holds_alternative<ShowSettings>(action)) {
		parts << u"settings"_q;
	} else if (std::holds_alternative<Cleanup>(action)) {
		parts << u"cleanup"_q;
	} else if (std::holds_alternative<FixPrevious>(action)) {
		parts << u"fixprevious"_q;
	}
	return parts.join(' ');
}

} // namespace Core::Cli
