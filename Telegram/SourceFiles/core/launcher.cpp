/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "core/launcher.h"

#include "base/platform/base_platform_file_utilities.h"
#include "base/platform/base_platform_info.h"
#include "base/concurrent_timer.h"
#include "base/options.h"
#include "core/cli/cli_activation.h"
#include "core/cli/cli_folders.h"
#include "core/cli/cli_notifications.h"
#include "core/cli/cli_output.h"
#include "core/cli/cli_proxy.h"
#include "core/cli/cli_theme.h"
#include "core/cli/cli_update.h"
#include "core/crash_reports.h"
#include "core/sandbox.h"
#include "core/update_checker.h"
#include "core/version.h"
#include "platform/platform_cli.h"
#include "platform/platform_launcher.h"
#include "platform/platform_specific.h"
#include "ui/main_queue_processor.h"

#include <QtCore/QFileInfo>
#include <QtCore/QLibraryInfo>
#include <QtCore/QLoggingCategory>
#include <QtCore/QStandardPaths>
#include <QtCore/QTemporaryFile>

extern "C" {
#include <libavutil/log.h>
#include <libavutil/mem.h>
} // extern "C"

namespace Core {
namespace {

constexpr auto kFFmpegMaxAllocation = size_t(320) * 1024 * 1024;

uint64 InstallationTag = 0;

base::options::toggle OptionHighDpiDownscale({
	.id = kOptionHighDpiDownscale,
	.name = "High DPI downscale",
	.description = "Follow system interface scale settings exactly"
		" (another approach, likely better quality).",
	.scope = [] {
		return !Platform::IsMac()
			&& QLibraryInfo::version() >= QVersionNumber(6, 8);
	},
	.restartRequired = true,
});

base::options::toggle OptionFreeType({
	.id = kOptionFreeType,
	.name = "FreeType font engine",
	.description = "Use the font engine from Linux instead of the system one.",
	.scope = base::options::windows | base::options::macos,
	.restartRequired = true,
});

class FilteredCommandLineArguments {
public:
	FilteredCommandLineArguments(int argc, char **argv);

	int &count();
	char **values();

private:
	int _count = 0;
	std::vector<QByteArray> _owned;
	std::vector<char*> _arguments;

	void pushArgument(const char *text);

};

FilteredCommandLineArguments::FilteredCommandLineArguments(
		int argc,
		char **argv) {
	// For now just pass only the first argument, the executable path.
	pushArgument(argc ? argv[0] : "");

#if defined Q_OS_WIN || defined Q_OS_MACOS
	if (OptionFreeType.value() || OptionHighDpiDownscale.value()) {
		pushArgument("-platform");
#ifdef Q_OS_WIN
		pushArgument("windows:fontengine=freetype");
#else // Q_OS_WIN
		pushArgument("cocoa:fontengine=freetype");
#endif // !Q_OS_WIN
	}
#endif // Q_OS_WIN || Q_OS_MACOS

	_arguments.push_back(nullptr);
}

int &FilteredCommandLineArguments::count() {
	_count = _arguments.size() - 1;
	return _count;
}

char **FilteredCommandLineArguments::values() {
	return _arguments.data();
}

void FilteredCommandLineArguments::pushArgument(const char *text) {
	_owned.emplace_back(text);
	_arguments.push_back(_owned.back().data());
}

QString DebugModeSettingPath() {
	return cWorkingDir() + u"tdata/withdebug"_q;
}

void WriteDebugModeSetting() {
	auto file = QFile(DebugModeSettingPath());
	if (file.open(QIODevice::WriteOnly)) {
		file.write(Logs::DebugEnabled() ? "1" : "0");
	}
}

void ComputeDebugMode(bool debug) {
	Logs::SetDebugEnabled(cAlphaVersion() != 0);
	const auto debugModeSettingPath = DebugModeSettingPath();
	auto file = QFile(debugModeSettingPath);
	if (file.exists() && file.open(QIODevice::ReadOnly)) {
		Logs::SetDebugEnabled(file.read(1) != "0");
#if defined _DEBUG && !defined Q_OS_MACOS
	} else {
		Logs::SetDebugEnabled(true);
#endif
	}
	if (debug) {
		Logs::SetDebugEnabled(true);
	}
	if (Logs::DebugEnabled()) {
		QLoggingCategory::setFilterRules("qt.qpa.gl.debug=true");
	}
}

void ComputeExternalUpdater() {
	auto locations = QStandardPaths::standardLocations(
		QStandardPaths::AppDataLocation);
	if (locations.isEmpty()) {
		locations << QString();
	}
	locations[0] = QDir::cleanPath(cWorkingDir());
	locations << QDir::cleanPath(cExeDir());
	for (const auto &location : locations) {
		const auto dir = location + u"/externalupdater.d"_q;
		for (const auto &info : QDir(dir).entryInfoList(QDir::Files)) {
			QFile file(info.absoluteFilePath());
			if (file.open(QIODevice::ReadOnly)) {
				QTextStream fileStream(&file);
				while (!fileStream.atEnd()) {
					const auto path = fileStream.readLine();
					if (path == (cExeDir() + cExeName())) {
						SetUpdaterDisabledAtStartup();
						return;
					}
				}
			}
		}
	}
}

QString InstallBetaVersionsSettingPath() {
	return cWorkingDir() + u"tdata/devversion"_q;
}

void WriteInstallBetaVersionsSetting() {
	QFile f(InstallBetaVersionsSettingPath());
	if (f.open(QIODevice::WriteOnly)) {
		f.write(cInstallBetaVersion() ? "1" : "0");
	}
}

void ComputeInstallBetaVersions() {
	const auto installBetaSettingPath = InstallBetaVersionsSettingPath();
	if (cAlphaVersion()) {
		cSetInstallBetaVersion(false);
	} else if (QFile::exists(installBetaSettingPath)) {
		QFile f(installBetaSettingPath);
		if (f.open(QIODevice::ReadOnly)) {
			cSetInstallBetaVersion(f.read(1) != "0");
		}
	} else if (AppBetaVersion) {
		WriteInstallBetaVersionsSetting();
	}
}

void ComputeInstallationTag() {
	InstallationTag = 0;
	auto file = QFile(cWorkingDir() + u"tdata/usertag"_q);
	if (file.open(QIODevice::ReadOnly)) {
		const auto result = file.read(
			reinterpret_cast<char*>(&InstallationTag),
			sizeof(uint64));
		if (result != sizeof(uint64)) {
			InstallationTag = 0;
		}
		file.close();
	}
	if (!InstallationTag) {
		auto generator = std::mt19937(std::random_device()());
		auto distribution = std::uniform_int_distribution<uint64>();
		do {
			InstallationTag = distribution(generator);
		} while (!InstallationTag);

		if (file.open(QIODevice::WriteOnly)) {
			file.write(
				reinterpret_cast<char*>(&InstallationTag),
				sizeof(uint64));
			file.close();
		}
	}
}

bool MoveLegacyAlphaFolder(const QString &folder, const QString &file) {
	const auto was = cExeDir() + folder;
	const auto now = cExeDir() + u"TelegramForcePortable"_q;
	if (QDir(was).exists() && !QDir(now).exists()) {
		const auto oldFile = was + "/tdata/" + file;
		const auto newFile = was + "/tdata/alpha";
		if (QFile::exists(oldFile) && !QFile::exists(newFile)) {
			if (!QFile(oldFile).copy(newFile)) {
				LOG(("FATAL: Could not copy '%1' to '%2'").arg(
					oldFile,
					newFile));
				return false;
			}
		}
		if (!QDir().rename(was, now)) {
			LOG(("FATAL: Could not rename '%1' to '%2'").arg(was, now));
			return false;
		}
	}
	return true;
}

bool MoveLegacyAlphaFolder() {
	if (!MoveLegacyAlphaFolder(u"TelegramAlpha_data"_q, u"alpha"_q)
		|| !MoveLegacyAlphaFolder(u"TelegramBeta_data"_q, u"beta"_q)) {
		return false;
	}
	return true;
}

bool CheckPortableVersionFolder() {
	if (!MoveLegacyAlphaFolder()) {
		return false;
	}

	const auto portable = cExeDir() + u"TelegramForcePortable"_q;
	QFile key(portable + u"/tdata/alpha"_q);
	if (cAlphaVersion()) {
		Assert(*AlphaPrivateKey != 0);

		cForceWorkingDir(portable);
		cSetPortable(true);
		QDir().mkpath(cWorkingDir() + u"tdata"_q);
		cSetAlphaPrivateKey(QByteArray(AlphaPrivateKey));
		if (!key.open(QIODevice::WriteOnly)) {
			LOG(("FATAL: Could not open '%1' for writing private key!"
				).arg(key.fileName()));
			return false;
		}
		QDataStream dataStream(&key);
		dataStream.setVersion(QDataStream::Qt_5_3);
		dataStream << quint64(cRealAlphaVersion()) << cAlphaPrivateKey();
		return true;
	}
	if (!QDir(portable).exists()) {
		return true;
	}
	cForceWorkingDir(portable);
	cSetPortable(true);
	if (!key.exists()) {
		return true;
	}

	if (!key.open(QIODevice::ReadOnly)) {
		LOG(("FATAL: could not open '%1' for reading private key. "
			"Delete it or reinstall private alpha version."
			).arg(key.fileName()));
		return false;
	}
	QDataStream dataStream(&key);
	dataStream.setVersion(QDataStream::Qt_5_3);

	quint64 v;
	QByteArray k;
	dataStream >> v >> k;
	if (dataStream.status() != QDataStream::Ok || k.isEmpty()) {
		LOG(("FATAL: '%1' is corrupted. "
			"Delete it or reinstall private alpha version."
			).arg(key.fileName()));
		return false;
	}
	cSetAlphaVersion(AppVersion * 1000ULL);
	cSetAlphaPrivateKey(k);
	cSetRealAlphaVersion(v);
	return true;
}

base::options::toggle OptionFractionalScalingEnabled({
	.id = kOptionFractionalScalingEnabled,
	.name = "Enable precise High DPI scaling",
	.description = "Follow system interface scale settings exactly.",
	.scope = base::options::windows | base::options::linux,
	.restartRequired = true,
});

} // namespace

const char kOptionFractionalScalingEnabled[] = "fractional-scaling-enabled";
const char kOptionHighDpiDownscale[] = "high-dpi-downscale";
const char kOptionFreeType[] = "freetype";

bool CanWriteToExecutableDir() {
#ifdef Q_OS_WIN
	auto probe = QTemporaryFile(cExeDir() + u"tdata_XXXXXX"_q);
	return probe.open();
#else
	return QFileInfo(cExeDir()).isWritable();
#endif
}

Launcher *Launcher::InstanceSetter::Instance = nullptr;

std::unique_ptr<Launcher> Launcher::Create(int argc, char *argv[]) {
	return std::make_unique<Platform::Launcher>(argc, argv);
}

Launcher::Launcher(int argc, char *argv[])
: _argc(argc)
, _argv(argv)
, _baseIntegration(new BaseIntegration(_argc, _argv))
, _initialWorkingDir(QDir::currentPath() + '/') {
	crl::toggle_fp_exceptions(true);

	base::Integration::Set(_baseIntegration);
}

Launcher::~Launcher() {
	base::Integration::Set(nullptr);
	InstanceSetter::Instance = nullptr;
}

void Launcher::init() {
	prepareSettings();
	initQtMessageLogging();

	QApplication::setApplicationName(u"TelegramDesktop"_q);

#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
	// fallback session management is useless for tdesktop since it doesn't have
	// any "are you sure you want to close this window?" dialogs
	// but it produces bugs like https://github.com/telegramdesktop/tdesktop/issues/5022
	// and https://github.com/telegramdesktop/tdesktop/issues/7549
	// and https://github.com/telegramdesktop/tdesktop/issues/948
	// more info: https://doc.qt.io/qt-5/qguiapplication.html#isFallbackSessionManagementEnabled
	QApplication::setFallbackSessionManagementEnabled(false);
#endif // Qt < 6.0.0

	initHook();
}

void Launcher::initHighDpi() {
#if QT_VERSION < QT_VERSION_CHECK(6, 2, 0)
	qputenv("QT_DPI_ADJUSTMENT_POLICY", "AdjustDpi");
#endif // Qt < 6.2.0

#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
	QApplication::setAttribute(Qt::AA_EnableHighDpiScaling, true);
#endif // Qt < 6.0.0

	if (OptionHighDpiDownscale.value()) {
		qputenv("QT_WIDGETS_HIGHDPI_DOWNSCALE", "1");
	} else {
		qunsetenv("QT_WIDGETS_HIGHDPI_DOWNSCALE");
	}

	if (OptionFractionalScalingEnabled.value()
			|| OptionHighDpiDownscale.value()) {
		QApplication::setHighDpiScaleFactorRoundingPolicy(
			Qt::HighDpiScaleFactorRoundingPolicy::PassThrough);
	} else {
		QApplication::setHighDpiScaleFactorRoundingPolicy(
			Qt::HighDpiScaleFactorRoundingPolicy::RoundPreferFloor);
	}
}

int Launcher::exec() {
	_arguments = readArguments();
	auto request = Cli::ParseArguments(_arguments.mid(1));
	if (const auto error = std::get_if<Cli::ParseError>(&request)) {
		return Cli::PrintError(*error);
	} else if (const auto help = std::get_if<Cli::Help>(&request)) {
		return Cli::PrintHelp(*help);
	} else if (std::holds_alternative<Cli::Version>(request)) {
		return Cli::PrintVersion();
	}
	const auto launch = std::get_if<Cli::Launch>(&request);
	if (!launch) {
		if (const auto result = Platform::RunCliCommand(request)) {
			return *result;
		}
		return Cli::PrintError({ Cli::Error::UnknownOption, 1 });
	}
	_launch = std::move(*launch);
	auto resolved = Cli::ResolveActivation(
		_launch.action,
		_initialWorkingDir);
	if (const auto error = std::get_if<Cli::ParseError>(&resolved)) {
		return Cli::PrintError(*error);
	}
	auto &activation = std::get<Cli::Activation>(resolved);
	init();

	if (std::holds_alternative<Cli::FixPrevious>(_launch.action)) {
		return psFixPrevious();
	}

	const auto proxy = std::get_if<Cli::Proxy>(&_launch.action);
	const auto folders = std::get_if<Cli::Folders>(&_launch.action);
	const auto update = std::get_if<Cli::CheckForUpdates>(&_launch.action);
	const auto theme = std::get_if<Cli::Theme>(&_launch.action);
	const auto notifications = std::get_if<Cli::Notifications>(
		&_launch.action);
	if (proxy || folders || update || theme || notifications) {
		auto argc = 1;
		char empty[] = "";
		char *argv[] = { _argc ? _argv[0] : empty, nullptr };
		auto app = QCoreApplication(argc, argv);
		const auto &directory = _launch.options.workingDirectory;
		if (update) {
			return Cli::RunUpdateCheck(*update, directory);
		} else if (notifications) {
			return Cli::RunNotifications(*notifications, directory);
		} else if (theme) {
			return Cli::RunTheme(*theme, directory, _initialWorkingDir);
		}
		return folders
			? Cli::RunFolders(*folders, directory)
			: Cli::RunProxy(*proxy, directory);
	}

	// Before Logs::start(), which is where the working directory gets
	// chosen: a translocated bundle never sees its TelegramForcePortable.
	if (!Platform::CheckAppTranslocation(activation)) {
		return 0;
	} else if (std::holds_alternative<Cli::Quit>(_launch.action)
		&& customWorkingDir()
		&& !QDir().mkpath(_launch.options.workingDirectory)) {
		return Cli::PrintFailure(u"Could not create working directory."_q);
	}

	// Must be started before Platform is started.
	Logs::start();
	base::options::init(cWorkingDir() + "tdata/experimental_options.json");

	// Must be called after options are inited.
	initHighDpi();
	initFFmpegMessageLogging();
	av_max_alloc(kFFmpegMaxAllocation);

	if (Logs::DebugEnabled()) {
		const auto openalLogPath = QDir::toNativeSeparators(
			cWorkingDir() + u"DebugLogs/last_openal_log.txt"_q);

		qputenv("ALSOFT_LOGLEVEL", "3");

#ifdef Q_OS_WIN
		_wputenv_s(
			L"ALSOFT_LOGFILE",
			openalLogPath.toStdWString().c_str());
#else // Q_OS_WIN
		qputenv(
			"ALSOFT_LOGFILE",
			QFile::encodeName(openalLogPath));
#endif // !Q_OS_WIN
	}

	// Must be started before Sandbox is created.
	Platform::start();
	ThirdParty::start();
	const auto result = executeApplication(std::move(activation));

	DEBUG_LOG(("Telegram finished, result: %1").arg(result));

	if (!UpdaterDisabled() && cRestartingUpdate()) {
		DEBUG_LOG(("Sandbox Info: executing updater to install update."));
		if (!launchUpdater(UpdaterLaunch::PerformUpdate)) {
			base::Platform::DeleteDirectory(cWorkingDir() + u"tupdates/temp"_q);
		}
	} else if (cRestarting()) {
		DEBUG_LOG(("Sandbox Info: executing Telegram because of restart."));
		launchUpdater(UpdaterLaunch::JustRelaunch);
	}

	CrashReports::Finish();
	ThirdParty::finish();
	Platform::finish();
	Logs::finish();

	return result;
}

QStringList Launcher::restartArguments(
		Cli::RestartTarget target,
		bool noUpdate) const {
	const auto restart = Cli::Restart{
		.target = target,
		.workingDirectory = customWorkingDir() ? cWorkingDir() : QString(),
		.debug = Logs::DebugEnabled(),
		.noUpdate = noUpdate,
		.settings = cRestartingToSettings(),
	};
	return Cli::RestartArguments(_launch.options, restart);
}

bool Launcher::validateCustomWorkingDir() {
	auto &directory = _launch.options.workingDirectory;
	if (directory.isEmpty() || directory == cWorkingDir()) {
		directory.clear();
		return false;
	}
	cSetPortable(false);
	cForceWorkingDir(directory);
	return true;
}

void Launcher::workingFolderReady() {
	srand((unsigned int)time(nullptr));

	ComputeDebugMode(_launch.options.debug);
	ComputeExternalUpdater();
	ComputeInstallBetaVersions();
	ComputeInstallationTag();
}

void Launcher::writeDebugModeSetting() {
	WriteDebugModeSetting();
}

void Launcher::writeInstallBetaVersionsSetting() {
	WriteInstallBetaVersionsSetting();
}

bool Launcher::checkPortableVersionFolder() {
	return CheckPortableVersionFolder();
}

QStringList Launcher::readArguments() const {
	if (const auto native = readArgumentsHook()) {
		return *native;
	}

	auto result = QStringList();
	result.reserve(_argc);
	for (auto i = 0; i != _argc; ++i) {
		result.push_back(base::FromUtf8Safe(_argv[i]));
	}
	return result;
}

const Cli::Launch &Launcher::launchRequest() const {
	return _launch;
}

QString Launcher::dataFile() const {
	const auto &key = _launch.options.dataKey;
	return key.isEmpty() ? u"data"_q : key;
}

const QStringList &Launcher::arguments() const {
	return _arguments;
}

QString Launcher::initialWorkingDir() const {
	return _initialWorkingDir;
}

bool Launcher::customWorkingDir() const {
	return !_launch.options.workingDirectory.isEmpty();
}

void Launcher::prepareSettings() {
	auto path = base::Platform::CurrentExecutablePath(_argc, _argv);
	LOG(("Executable path before check: %1").arg(path));
	if (cExeName().isEmpty()) {
		LOG(("WARNING: Could not compute executable path, some features will be disabled."));
	}

	auto &directory = _launch.options.workingDirectory;
	if (!directory.isEmpty()) {
		directory = QDir(directory).absolutePath() + '/';
	}
}

void Launcher::initQtMessageLogging() {
	static QtMessageHandler OriginalMessageHandler = nullptr;
	OriginalMessageHandler = qInstallMessageHandler([](
			QtMsgType type,
			const QMessageLogContext &context,
			const QString &msg) {
		if (OriginalMessageHandler) {
			OriginalMessageHandler(type, context, msg);
		}
		// Warnings carry RHI and DirectComposition diagnostics of user reports.
		if (Logs::DebugEnabled()
			|| !Logs::started()
			|| type == QtWarningMsg
			|| type == QtCriticalMsg) {
			if (!Logs::WritingEntry()) {
				// Sometimes Qt logs something inside our own logging.
				LOG((msg));
			}
		}
	});
}

void Launcher::initFFmpegMessageLogging() {
	av_log_set_level(AV_LOG_WARNING);
	av_log_set_callback([](void *ptr, int level, const char *fmt, va_list vl) {
		va_list copy;
		va_copy(copy, vl);
		av_log_default_callback(ptr, level, fmt, copy);
		va_end(copy);

		// The callback is called for all the levels, we filter ourselves,
		// the color tint is in the high byte of the level.
		if (!Logs::DebugEnabled() || (level & 0xff) > av_log_get_level()) {
			return;
		}

		// One message can be logged in several calls and it can be cut
		// together with the trailing newline, so check the full length.
		thread_local auto prefix = 1;
		thread_local auto accumulated = QByteArray();
		char line[1024] = { 0 };
		const auto length = av_log_format_line2(
			ptr, level, fmt, vl, line, sizeof(line), &prefix);
		accumulated.append(line);
		if (accumulated.endsWith('\n') || length >= int(sizeof(line))) {
			const auto msg = accumulated.trimmed();
			accumulated.clear();
			LOG((QString::fromUtf8(msg)));
		}
	});
}

uint64 Launcher::installationTag() const {
	return InstallationTag;
}

QByteArray Launcher::instanceHash() const {
	static const auto Result = [&] {
		QByteArray h(32, 0);
		if (customWorkingDir()) {
			const auto d = QFile::encodeName(
				QDir(cWorkingDir()).absolutePath());
			hashMd5Hex(d.constData(), d.size(), h.data());
		} else {
			const auto f = QFile::encodeName(cExeDir() + cExeName());
			hashMd5Hex(f.constData(), f.size(), h.data());
		}
		return h;
	}();
	return Result;
}

int Launcher::executeApplication(Cli::Activation activation) {
	FilteredCommandLineArguments arguments(_argc, _argv);
	Sandbox sandbox(arguments.count(), arguments.values());
	Ui::MainQueueProcessor processor;
	base::ConcurrentTimerEnvironment environment;
	return sandbox.start(std::move(activation));
}

} // namespace Core
