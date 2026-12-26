/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "core/cli/cli_restart.h"

#include "base/basic_types.h"
#include "core/cli/cli_activation.h"
#include "core/cli/cli_options.h"

namespace Core::Cli {

QStringList RestartArguments(
		const StartupOptions &options,
		const Restart &restart) {
	auto result = QStringList();
	const auto append = [&](Key key, const QString &value) {
		const auto name = RestartName(key);
		if (restart.target == RestartTarget::Application
			&& value.startsWith('-')) {
			result << (name + '=' + value);
		} else {
			result << name << value;
		}
	};
	if (restart.debug) {
		result << RestartName(Key::Debug);
	}
	if (options.noLogFile && restart.target == RestartTarget::Application) {
		result << RestartName(Key::NoLogFile);
	}
	if (options.autoStart) {
		result << RestartName(Key::AutoStart);
	}
	if (options.startInTray) {
		result << RestartName(Key::StartInTray);
	}
	if (!options.dataKey.isEmpty() && options.dataKey != u"data"_q) {
		append(Key::DataKey, options.dataKey);
	}
	if (!restart.workingDirectory.isEmpty()) {
		if (restart.target == RestartTarget::MacUpdater) {
			result << u"-workdir_custom"_q;
		} else {
			append(Key::WorkDir, restart.workingDirectory);
		}
	}
	if (restart.target != RestartTarget::WindowsUpdater) {
		if (restart.noUpdate) {
			result << RestartName(Key::NoUpdate);
		}
		if (restart.settings) {
			result << RestartName(Key::Settings);
		}
	}
	return result;
}

QStringList UntranslocatedArguments(
		const Launch &launch,
		const Activation &activation) {
	const auto &options = launch.options;
	const auto restart = Restart{
		.workingDirectory = options.workingDirectory,
		.debug = options.debug,
		.noUpdate = options.noUpdate,
		.settings = activation.settings,
	};
	auto result = RestartArguments(options, restart);
	result << RestartName(Key::Untranslocated);
	if (options.testAgent) {
		result << RestartName(Key::TestAgent);
	}
	if (options.scale) {
		result << RestartName(Key::Scale) << QString::number(*options.scale);
	}
	if (std::holds_alternative<Quit>(launch.action)) {
		result << RestartName(Key::Quit);
	} else if (std::holds_alternative<Cleanup>(launch.action)) {
		result << RestartName(Key::Cleanup);
	} else if (!activation.urls.isEmpty()) {
		result << OptionName(Key::Separator);
		for (const auto &url : activation.urls) {
			result << url.toString(QUrl::FullyEncoded);
		}
	}
	return result;
}

} // namespace Core::Cli
