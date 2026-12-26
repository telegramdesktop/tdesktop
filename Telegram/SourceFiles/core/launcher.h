/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "core/cli/cli_parser.h"
#include "core/cli/cli_restart.h"
#include "core/base_integration.h"

namespace Core {

extern const char kOptionFractionalScalingEnabled[];
extern const char kOptionHighDpiDownscale[];
extern const char kOptionFreeType[];

[[nodiscard]] bool CanWriteToExecutableDir();

namespace Cli {
struct Activation;
} // namespace Cli

class Launcher {
public:
	Launcher(int argc, char *argv[]);

	static std::unique_ptr<Launcher> Create(int argc, char *argv[]);

	static Launcher &Instance() {
		Expects(InstanceSetter::Instance != nullptr);

		return *InstanceSetter::Instance;
	}

	int exec();

	[[nodiscard]] const Cli::Launch &launchRequest() const;
	[[nodiscard]] QString dataFile() const;
	[[nodiscard]] const QStringList &arguments() const;
	QString initialWorkingDir() const;
	bool customWorkingDir() const;

	uint64 installationTag() const;
	QByteArray instanceHash() const;

	bool checkPortableVersionFolder();
	bool validateCustomWorkingDir();
	void workingFolderReady();
	void writeDebugModeSetting();
	void writeInstallBetaVersionsSetting();

	virtual ~Launcher();

protected:
	enum class UpdaterLaunch {
		PerformUpdate,
		JustRelaunch,
	};

	[[nodiscard]] QStringList restartArguments(
		Cli::RestartTarget target,
		bool noUpdate) const;

private:
	void prepareSettings();
	void initQtMessageLogging();
	void initFFmpegMessageLogging();

	[[nodiscard]] QStringList readArguments() const;
	virtual std::optional<QStringList> readArgumentsHook() const {
		return std::nullopt;
	}

	void init();
	virtual void initHook() {
	}
	virtual void initHighDpi();

	virtual bool launchUpdater(UpdaterLaunch action) = 0;

	int executeApplication(Cli::Activation activation);

	struct InstanceSetter {
		InstanceSetter(not_null<Launcher*> instance) {
			Expects(Instance == nullptr);

			Instance = instance;
		}

		static Launcher *Instance;
	};
	InstanceSetter _setter = { this };

	int _argc;
	char **_argv;
	QStringList _arguments;
	Cli::Launch _launch;
	// Never freed: background threads may still be inside a log call at exit.
	const not_null<BaseIntegration*> _baseIntegration;

	QString _initialWorkingDir;

};

} // namespace Core
