/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "core/cli/cli_output.h"

#include "base/platform/base_platform_info.h"
#include "base/basic_types.h"
#include "core/cli/cli_folders.h"
#include "core/cli/cli_options.h"
#include "core/update_channel.h"
#include "core/version.h"
#include "platform/platform_cli.h"
#include "ui/style/style_core_scale.h"

#include <QtCore/QDataStream>
#include <QtCore/QFile>
#include <array>

#ifdef Q_OS_MAC
#include "base/platform/base_platform_file_utilities.h"

#include <QtCore/QResource>
#elif !defined Q_OS_WIN
#include <ksandbox.h>
#endif

namespace Core::Cli {
namespace {

[[nodiscard]] int Print(const QByteArray &text, int code) {
	if (!Platform::WriteCliOutput(text, code != 0)) {
		return code ? code : 1;
	}
	return code;
}

[[nodiscard]] QByteArray HelpText(Help topic, int columns, bool color) {
	const auto bold = color ? "\033[1m" : "";
	const auto blue = color ? "\033[38;2;72;204;255m" : "";
	const auto dim = color ? "\033[2m" : "";
	const auto reset = color ? "\033[0m" : "";
	auto text = QByteArray();
	const auto heading = [&](const QByteArray &title) {
		text += bold;
		text += title;
		text += reset;
		text += '\n';
	};
	const auto row = [&](
			QByteArray name,
			QByteArray value,
			QByteArray description) {
		const auto width = int(name.size())
			+ (value.isEmpty() ? 0 : int(value.size()) + 1);
		text += "  ";
		text += blue + name + reset;
		if (!value.isEmpty()) {
			text += ' ' + (dim + value + reset);
		}
		if (columns && columns < 64) {
			text += "\n      ";
		} else {
			text += QByteArray(std::max(2, 26 - width), ' ');
		}
		text += description + '\n';
	};
	const auto section = [&](
			const char *title,
			std::initializer_list<Key> keys) {
		text += '\n';
		heading(title);
		for (const auto key : keys) {
			const auto &option = kOptions[int(key)];
			auto name = QByteArray(option.name);
			if (option.rule == Rule::Alone) {
				name = option.alias + QByteArray(", ") + name;
			}
			auto description = QByteArray(option.description);
			if (key == Key::Scale) {
				description = QString::fromUtf8(description)
					.arg(style::kScaleMin)
					.arg(style::kScaleMax)
					.toUtf8();
			}
			row(name, option.value, description);
		}
	};
	if (topic == Help::Notifications) {
		heading("Manage desktop notifications");
		text += "\n  Telegram --notifications [ACTION] [--json]"
			" [--workdir DIR]\n\n"
			"With no action, print 'enabled' or 'disabled' as in the tray.\n"
			"Use --json to include sound and flashing settings.\n\n";
		heading("Actions");
		row("enable", "", "Enable popups and restore previous alerts");
		row("disable", "", "Mute popups, sounds and flashing");
		row("toggle", "", "Switch notifications on or off");
	} else if (topic == Help::Theme) {
		heading("Manage desktop themes");
		text += "\n  Telegram --theme [ACTION] [--json] [--workdir DIR]\n\n"
			"With no action, print the current theme path or 'default'.\n\n";
		heading("Actions");
		row("apply", "FILE", "Load a .tdesktop-theme or .tdesktop-palette");
		row("reset", "", "Restore the default day or night theme");
	}
	if (topic == Help::Theme || topic == Help::Notifications) {
		section("Options", { Key::Json, Key::WorkDir });
		text += "\nRequires a running, unlocked instance"
			" with local automation enabled.\n";
		return text;
	}
	if (topic == Help::Proxy) {
		heading("Manage Telegram proxies");
		text += "\n  Telegram --proxy ACTION [ARG] [--json]"
			" [--workdir DIR]\n\n";
		heading("Proxies");
		row("list", "", "List saved proxies");
		row("check", "[ID|all]", "Test the selected or saved proxies");
		row("add", "LINK", "Save a proxy without enabling it");
		row("remove", "ID|LINK", "Remove a saved proxy");
		row("use", "ID|LINK", "Select and enable a saved proxy");
		row("next", "", "Switch to the next proxy");
		text += '\n';
		heading("Connection");
		row("status", "", "Show the active account's connection to Telegram");
		row("enable", "", "Enable the selected or last saved proxy");
		row("disable", "", "Connect without a proxy");
		row("toggle", "", "Turn the proxy on or off");
		row("system", "", "Use system proxy settings");
		section("Options", { Key::Json, Key::WorkDir });
		text += '\n';
		heading("Examples");
		text += "  Telegram --proxy check all --json\n"
			"  Telegram --proxy list --json\n"
			"  Telegram --proxy use 0\n"
			"  Telegram --proxy add - < proxy.txt\n"
			"\nRequires a running instance with local automation enabled.\n"
			"IDs are positions in the current list, starting at 0.\n"
			"Use '-' for LINK to keep secrets out of the command line.\n";
		text += "\n";
		heading("Check and status exit codes");
		text += "  0  Available or connected\n"
			"  1  Command failed or check incomplete\n"
			"  2  Invalid arguments\n"
			"  3  Not connected, or a proxy is unavailable or timed out\n";
		return text;
	}
	heading(AppName.utf8());
	text += "\n  Telegram [options] [--] [FILE ... | URL ...]\n";
	section("General", { Key::Help, Key::Version });
	section(
		"Startup",
		{
			Key::WorkDir,
			Key::DataKey,
			Key::Scale,
			Key::StartInTray,
			Key::AutoStart,
			Key::NoUpdate,
			Key::NoLogFile,
			Key::Debug,
		});
	section(
		"Actions",
		{
			Key::Settings,
			Key::Proxy,
			Key::Folders,
			Key::CheckForUpdates,
			Key::Quit,
		});
	section(
		"Local automation (requires a running, unlocked instance)",
		{ Key::Theme, Key::Notifications, Key::Json });
	text += '\n';
	heading("Examples");
	text += "  Telegram --start-in-tray\n"
		"  Telegram --workdir ./TelegramWork\n"
		"  Telegram --proxy next\n"
		"  Telegram --check-for-updates --json\n"
		"  Telegram --theme apply ./night.tdesktop-theme\n"
		"\nFor details, run e.g. 'Telegram --theme --help'.\n";
	return text;
}

template <Help Topic>
[[nodiscard]] QByteArray FormatHelp(int columns, bool color) {
	return HelpText(Topic, columns, color);
}

[[nodiscard]] QByteArray VersionChannel() {
	if constexpr (BuildIsCanary) {
		auto result = QByteArray(
			(BuildUpdateChannel == Updates::Channel::CanaryPrivate)
			? "Private Canary #"
			: "Public Canary #");
		result += QByteArray::number(CanaryBuildCounter);
		if (CanaryCommitHash[0]) {
			result += ' ';
			result += CanaryCommitHash;
		}
		return result;
	} else if (AppAlphaVersion) {
		return "Alpha " + QByteArray::number(AppAlphaVersion);
	} else if (AppBetaVersion
			|| BuildUpdateChannel == Updates::Channel::Beta) {
		return "Beta";
	}
	return "Stable";
}

[[nodiscard]] QByteArray VersionPackage() {
	if constexpr (Platform::IsMacStoreBuild()) {
		return "Mac App Store";
	} else if constexpr (Platform::IsWindowsStoreBuild()) {
		return "Microsoft Store";
	}
#if !defined Q_OS_WIN && !defined Q_OS_MAC
	if (KSandbox::isSnap()) {
		return "Snap";
	} else if (KSandbox::isFlatpak()) {
		return "Flatpak";
	} else if (!qEnvironmentVariableIsEmpty("APPIMAGE")) {
		return "AppImage";
	}
#endif
	return {};
}

[[nodiscard]] QByteArray VersionLogo(QFile &file) {
	auto stream = QDataStream(&file);
	auto result = QByteArray();
	while (!stream.atEnd()) {
		auto indent = quint8();
		auto colors = quint8();
		auto spans = quint8();
		stream >> indent >> colors >> spans;
		if (stream.status() != QDataStream::Ok || colors > 31) {
			return {};
		}
		auto palette = std::array<QByteArray, 32>();
		for (auto i = 1; i <= colors; ++i) {
			auto r = quint8();
			auto g = quint8();
			auto b = quint8();
			stream >> r >> g >> b;
			palette[i] = QByteArray::number(r)
				+ ';'
				+ QByteArray::number(g)
				+ ';'
				+ QByteArray::number(b)
				+ 'm';
		}
		result += QByteArray(indent, ' ');
		for (auto i = 0; i != spans; ++i) {
			auto span = quint16();
			stream >> span;
			// Six bits for glyph or solid width, five per color.
			const auto glyph = span >> 10;
			const auto fg = (span >> 5) & 31;
			const auto bg = span & 31;
			if (!fg || fg > colors || bg > colors) {
				return {};
			}
			result += "\033[38;2;" + palette[fg];
			if (bg) {
				result += "\033[48;2;" + palette[bg];
			}
			result += (glyph < 32)
				? QString(QChar(0x2580 + glyph)).toUtf8()
				: QString(glyph - 31, u'█').toUtf8();
			result += "\033[0m";
		}
		result += '\n';
	}
	return (stream.status() == QDataStream::Ok) ? result : QByteArray();
}

[[nodiscard]] QByteArray VersionText(int columns, bool color) {
	const auto version = QByteArray(AppVersionStr) + ' ' + VersionChannel();
	auto details = QByteArray(TDESKTOP_BUILD_CONFIG);
	if (const auto package = VersionPackage(); !package.isEmpty()) {
		details += " / " + package;
	}
	details += "\nBuilt " __DATE__ "\nQt " QT_VERSION_STR "\n";
	if (color && columns >= 54) {
#ifdef Q_OS_MAC
		QResource::registerResource(
			base::Platform::BundledResourcesPath() + u"/Telegram.rcc"_q);
#endif
		auto file = QFile(u":/gui/art/version.bin"_q);
		if (file.open(QIODevice::ReadOnly)) {
			return "\033[38;2;245;251;255mTelegram "
				"\033[38;2;72;204;255mDesktop\033[0m "
				+ version
				+ '\n'
				+ "\033[38;2;130;148;174m"
				+ details
				+ "\033[0m\n"
				+ VersionLogo(file);
		}
	}
	const auto text = AppName.utf8() + ' ' + version + '\n' + details;
	if (columns >= 30) {
		return text
			+ QByteArray(
			"\n"
			"          .:++####++:.\n"
			"       :+##############+:\n"
			"     :####################:\n"
			"   .+######################+.\n"
			"   ###############++.  ######\n"
			"  :###########+.      +######:\n"
			"  +#######+.    .+#   #######+\n"
			"  +####+.    .+##    .#######+\n"
			"  :###########.      +#######:\n"
			"   ############+:    ########\n"
			"   '+#############+:+######+'\n"
			"     :####################:\n"
			"       :+##############+:\n"
			"          ':++####++:'\n");
	}
	return text;
}

} // namespace

int PrintHelp(Help topic) {
	if (topic == Help::Folders) {
		return PrintFoldersHelp();
	}
	const auto format = (topic == Help::Proxy)
		? FormatHelp<Help::Proxy>
		: (topic == Help::Theme)
		? FormatHelp<Help::Theme>
		: (topic == Help::Notifications)
		? FormatHelp<Help::Notifications>
		: FormatHelp<Help::General>;
	return Platform::WriteFormattedCliOutput(format) ? 0 : 1;
}

int PrintVersion() {
	return Platform::WriteFormattedCliOutput(VersionText) ? 0 : 1;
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
