/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "core/cli/cli_parser.h"

#include "base/basic_types.h"
#include "core/cli/cli_options.h"
#include "core/version.h"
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
	case Error::Conflict: return u"Incompatible launch actions."_q;
	case Error::InvalidInstall: return CommandUsage(Key::InstallUpdate);
	case Error::InvalidHelper: return CommandUsage(Key::WebviewHelper);
	}
	Unexpected("Invalid CLI error.");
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
			&& name.size() > 1
			&& name[1] != u'-') {
			++i;
			continue;
		}
#endif // Q_OS_MACOS
		if (!option || !Platform::CliOptionAvailable(*option)) {
			return ParseError{ Error::UnknownOption, index };
		}
		const auto key = option->key;
		const auto first = seen.none() && targets.isEmpty();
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
					? ParseResult(Help())
					: ParseResult(Version());
			} else if (option->isAction()) {
				if (action != Key::Unknown || !targets.isEmpty()) {
					return ParseError{ Error::Conflict, index };
				}
				action = key;
			}
			break;
		}
		seen.set(int(key));
	}
	options.testAgent = has(Key::TestAgent);
	options.debug = has(Key::Debug) || options.testAgent;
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
			return ParseError{ Error::Conflict };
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

QString HelpText() {
	const auto separator = OptionName(Key::Separator);
	auto result = AppName.utf16()
		+ u"\nUsage: Telegram [options] [%1] [FILE ... | URL ...]\n\n"_q
			.arg(separator);
	auto alone = QStringList();
	auto actions = QStringList();
	auto background = QStringList();
	auto maintenance = QStringList();
	for (const auto &option : kOptions) {
		if (!option.description) {
			continue;
		}
		auto names = QString::fromLatin1(option.name);
		if (option.rule == Rule::Alone) {
			alone.push_back(names);
		} else if (option.rule == Rule::Background) {
			background.push_back(names);
		} else if (option.isAction()) {
			actions.push_back(names);
			if (option.rule == Rule::Maintenance) {
				maintenance.push_back(names);
			}
		}
		if (option.alias) {
			names += u", "_q + QString::fromLatin1(option.alias);
		}
		if (option.value) {
			names += ' ' + QString::fromLatin1(option.value);
		}
		result += u"  %1%2\n"_q.arg(
			names.leftJustified(32, ' '),
			QString::fromLatin1(option.description));
	}
	result += u"\nRun %1 without other arguments.\n"
		"Use files, URLs, %2 separately.\n"
		"Do not combine %3 with %4.\n"_q
		.arg(alone.join(u" or "_q))
		.arg(actions.join(u" or "_q))
		.arg(maintenance.join(u" or "_q))
		.arg(background.join(u" or "_q));
	result += u"Startup options only affect a new instance.\n"
		"Use %1 before file names starting with '-'.\n"
		"Use --option=value if the value starts with '-'.\n"
		"Scale must be between %2 and %3 percent.\n"
		"Keys accept ASCII letters, digits, '-' and '_'.\n"_q
		.arg(separator)
		.arg(style::kScaleMin)
		.arg(style::kScaleMax);
	return result;
}

QString ErrorText(ParseError error) {
	const auto prefix = error.argument
		? u"Argument %1: "_q.arg(error.argument)
		: QString();
	return prefix
		+ Explanation(error.error)
		+ u" Try %1.\n"_q.arg(OptionName(Key::Help));
}

QString LogSummary(const Launch &launch) {
	const auto &options = launch.options;
	auto parts = QStringList();
	if (options.debug) {
		parts << u"debug"_q;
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
