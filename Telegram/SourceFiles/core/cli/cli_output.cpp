/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "core/cli/cli_output.h"

#include "base/platform/base_platform_info.h"
#include "base/basic_types.h"
#include "core/cli/cli_parser.h"
#include "core/update_channel.h"
#include "core/version.h"
#include "platform/platform_cli.h"

#include <QtCore/QFile>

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
		auto file = QFile(u":/gui/art/version.txt"_q);
		if (file.open(QIODevice::ReadOnly | QIODevice::Text)) {
			return "\033[38;2;245;251;255mTelegram "
				"\033[38;2;72;204;255mDesktop\033[0m "
				+ version
				+ '\n'
				+ "\033[38;2;130;148;174m"
				+ details
				+ "\033[0m\n"
				+ file.readAll().replace("\\e", "\033");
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

int PrintHelp() {
	return Print(HelpText().toUtf8(), 0);
}

int PrintVersion() {
	return Platform::WriteCliVersion(VersionText) ? 0 : 1;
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
