/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "logs.h"

#include "core/crash_reports.h"
#include "core/launcher.h"
#include "core/update_channel.h"
#include "core/version.h"
#include "mtproto/facade.h"
#include "platform/platform_specific.h"

namespace {

constexpr auto kLogPartMinutes = 15;

std::atomic<int> ThreadCounter/* = 0*/;
thread_local bool WritingEntryFlag/* = false*/;
thread_local bool LockingPartsFlag = false;

class WritingEntryScope final {
public:
	WritingEntryScope() {
		WritingEntryFlag = true;
	}
	~WritingEntryScope() {
		WritingEntryFlag = false;
	}
};

[[nodiscard]] int32 CurrentLogPart(tm &local) {
	const auto now = time(nullptr);
	mylocaltime(&local, &now);
	return (local.tm_hour * 60 + local.tm_min) / kLogPartMinutes;
}

} // namespace

enum LogDataType {
	LogDataMain,
	LogDataDebug,
	LogDataMtp,

	LogDataCount
};

QMutex *_logsMutex(LogDataType type) {
	static QMutex *LogsMutexes = 0;
	if (!LogsMutexes) {
		LogsMutexes = new QMutex[LogDataCount];
	}
	return &LogsMutexes[type];
}

QString _logsFilePath(LogDataType type, const QString &postfix = QString()) {
	QString path(cWorkingDir());
	switch (type) {
	case LogDataMain: path += u"log"_q + postfix + u".txt"_q; break;
	case LogDataDebug: path += u"DebugLogs/log"_q + postfix + u".txt"_q; break;
	case LogDataMtp: path += u"DebugLogs/mtp"_q + postfix + u".txt"_q; break;
	}
	return path;
}

QString _logsEntryStart() {
	static thread_local auto threadId = ThreadCounter++;
	static auto index = std::atomic<uint64>(1);

	const auto tm = QDateTime::currentDateTime();

	return QString("[%1 %2-%3]").arg(tm.toString("hh:mm:ss.zzz"), QString("%1").arg(threadId, 2, 10, QChar('0'))).arg(index.fetch_add(1, std::memory_order_relaxed), 7, 10, QChar('0'));
}

class LogsDataFields {
public:

	LogsDataFields();

	[[nodiscard]] bool mainEnabled() const;
	[[nodiscard]] bool openMain();
	[[nodiscard]] bool finishStartup();
	[[nodiscard]] bool instanceChecked() const;

	void closeMain() {
		QMutexLocker lock(_logsMutex(LogDataMain));
		WritingEntryScope scope;

		const auto file = files[LogDataMain].get();
		if (file && file->isOpen()) {
			file->close();
		}
	}

	QString full() {
		const auto file = files[LogDataMain].get();
		if (!file || !file->isOpen()) {
			return QString();
		}

		QFile out(file->fileName());
		if (out.open(QIODevice::ReadOnly)) {
			return QString::fromUtf8(out.readAll());
		}
		return QString();
	}

	void write(LogDataType type, const QString &msg) {
		if (type != LogDataMain && LockingPartsFlag) {
			return; // a fatal report raised while locking parts can't wait for their locks
		}
		const auto locking = gsl::finally([=] {
			if (type != LogDataMain) {
				LockingPartsFlag = false;
			}
		});
		auto lock = QMutexLocker(_logsMutex(type));
		if (type != LogDataMain) {
			auto local = tm();
			if (CurrentLogPart(local) != part) {
				lock.unlock(); // reopenDebug() and LOG() must run with no log mutex held
				for (const auto &failure : reopenDebug()) {
					LOG((failure));
				}
				lock.relock();
			}
			LockingPartsFlag = true;
		}
		WritingEntryScope scope;

		const auto file = files[type].get();
		if (file && file->isOpen()) {
			file->write(msg.toUtf8());
			file->flush();
		}
	}

private:
	std::unique_ptr<QFile> files[LogDataCount];

	int32 part = -1;
	bool _instanceChecked = false;

	bool reopen(LogDataType type, int32 dayIndex, const QString &postfix) {
		if (files[type] && files[type]->isOpen()) {
			if (type == LogDataMain) {
				if (!postfix.isEmpty()) {
					return true;
				}
			} else {
				files[type]->close();
			}
		}

		auto mode = QIODevice::WriteOnly | QIODevice::Text;
		if (type == LogDataMain) { // we can call LOG() in LogDataMain reopen - mutex not locked
			if (postfix.isEmpty()) { // instance checked, need to move to log.txt
				Assert(!files[type]->fileName().isEmpty()); // one of log_startXX.txt should've been opened already

				const auto startName = files[type]->fileName();
				const auto targetName = _logsFilePath(type, postfix);

				auto target = QFile(targetName);
				if (target.exists() && !target.remove()) {
					LOG(("Could not replace log.txt: %1").arg(
						target.errorString()));
					return false;
				}

				files[type]->close();

				const auto reopenStart = [&](const QString &name) {
					files[type]->setFileName(name);
					return files[type]->open(mode | QIODevice::Append);
				};

				auto source = QFile(startName);
				if (!source.rename(targetName)) {
					if (reopenStart(startName)) {
						LOG(("Could not move startup log: %1").arg(
							source.errorString()));
					}
					return false;
				}
				if (!reopenStart(targetName)) {
					LOG(("Could not open log.txt: %1").arg(
						files[type]->errorString()));
					return false;
				}
				LOG(("Moved logging from '%1' to 'log.txt'.").arg(
					QFileInfo(startName).fileName()));

				_instanceChecked = true;

				// delete all other log_startXX.txt that we can
				const auto working = QDir(cWorkingDir());
				QStringList oldlogs = working.entryList(QStringList("log_start*.txt"), QDir::Files);
				for (QStringList::const_iterator i = oldlogs.cbegin(), e = oldlogs.cend(); i != e; ++i) {
					QString oldlog = cWorkingDir() + *i, oldlogend = i->mid(u"log_start"_q.size());
					if (oldlogend.size() == 1 + u".txt"_q.size()
						&& oldlogend.at(0).isDigit()
						&& QStringView(oldlogend).mid(1) == u".txt"_q) {
						bool removed = QFile(oldlog).remove();
						LOG(("Old start log '%1' found, deleted: %2").arg(*i, Logs::b(removed)));
					}
				}

				return true;
			} else {
				bool found = false;
				int32 oldest = -1; // find not existing log_startX.txt or pick the oldest one (by lastModified)
				QDateTime oldestLastModified;
				for (int32 i = 0; i < 10; ++i) {
					QString trying = _logsFilePath(type, u"_start%1"_q.arg(i));
					files[type]->setFileName(trying);
					if (!files[type]->exists()) {
						found = true;
						break;
					}
					QDateTime lastModified = QFileInfo(trying).lastModified();
					if (oldest < 0 || lastModified < oldestLastModified) {
						oldestLastModified = lastModified;
						oldest = i;
					}
				}
				if (!found) {
					files[type]->setFileName(_logsFilePath(type, u"_start%1"_q.arg(oldest)));
				}
			}
		} else {
			files[type]->setFileName(_logsFilePath(type, postfix));
			if (files[type]->exists()) {
				if (files[type]->open(QIODevice::ReadOnly | QIODevice::Text)) {
					if (QString::fromUtf8(files[type]->readLine()).toInt() == dayIndex) {
						mode |= QIODevice::Append;
					}
					files[type]->close();
				}
			} else {
				QDir().mkdir(cWorkingDir() + u"DebugLogs"_q);
			}
		}
		if (files[type]->open(mode)) {
			if (type != LogDataMain) {
				files[type]->write(((mode & QIODevice::Append)
					? qsl("\
----------------------------------------------------------------\n\
NEW LOGGING INSTANCE STARTED!!!\n\
----------------------------------------------------------------\n")
					: qsl("%1\n").arg(dayIndex)).toUtf8());
				files[type]->flush();
			}

			return true;
		}
		return false;
	}

	[[nodiscard]] QStringList reopenDebug() {
		LockingPartsFlag = true;
		const auto locking = gsl::finally([] { LockingPartsFlag = false; });
		WritingEntryScope scope;
		const auto debugLock = QMutexLocker(_logsMutex(LogDataDebug));
		const auto mtpLock = QMutexLocker(_logsMutex(LogDataMtp));

		auto local = tm();
		const auto newPart = CurrentLogPart(local);
		if (newPart == part) {
			return {};
		}
		part = newPart;

		const auto dayIndex = (local.tm_year + 1900) * 10000
			+ (local.tm_mon + 1) * 100
			+ local.tm_mday;
		const auto minutes = part * kLogPartMinutes;
		const auto postfix = u"_%1_%2"_q
			.arg(minutes / 60, 2, 10, QChar('0'))
			.arg(minutes % 60, 2, 10, QChar('0'));

		auto failures = QStringList();
		for (const auto type : { LogDataDebug, LogDataMtp }) {
			if (!reopen(type, dayIndex, postfix)) {
				failures.push_back(u"Could not open debug log '%1': %2"_q.arg(
					files[type]->fileName(),
					files[type]->errorString()));
			}
		}
		return failures;
	}

};

LogsDataFields::LogsDataFields() {
	const auto &options = Core::Launcher::Instance().launchRequest().options;
	for (auto i = 0; i < LogDataCount; ++i) {
		if (i != LogDataMain || !options.noLogFile) {
			files[i] = std::make_unique<QFile>();
		}
	}
}

bool LogsDataFields::mainEnabled() const {
	return files[LogDataMain] != nullptr;
}

bool LogsDataFields::openMain() {
	return !mainEnabled() || reopen(LogDataMain, 0, u"start"_q);
}

bool LogsDataFields::finishStartup() {
	if (mainEnabled()) {
		return reopen(LogDataMain, 0, QString());
	}
	_instanceChecked = true;
	return true;
}

bool LogsDataFields::instanceChecked() const {
	return _instanceChecked;
}

LogsDataFields *LogsData = 0;

using LogsInMemoryList = QList<QPair<LogDataType, QString>>;
LogsInMemoryList *LogsInMemory = 0;
LogsInMemoryList *DeletedLogsInMemory = SharedMemoryLocation<LogsInMemoryList, 0>();

QString LogsBeforeSingleInstanceChecked; // LogsInMemory already dumped in LogsData, but LogsData is about to be deleted

void _logsWrite(LogDataType type, const QString &msg) {
	if (LogsData && (type == LogDataMain || LogsData->instanceChecked())) {
		if (type == LogDataMain || Logs::DebugEnabled()) {
			LogsData->write(type, msg);
		}
	} else if (LogsInMemory != DeletedLogsInMemory) {
		if (!LogsInMemory) {
			LogsInMemory = new LogsInMemoryList;
		}
		LogsInMemory->push_back({ type, msg });
	} else if (!LogsBeforeSingleInstanceChecked.isEmpty() && type == LogDataMain) {
		LogsBeforeSingleInstanceChecked += msg;
	}
}

namespace Logs {
namespace {

bool DebugModeEnabled = false;

[[maybe_unused]] void MoveOldDataFiles(const QString &wasDir) {
	if (wasDir.isEmpty()) {
		return;
	}
	QFile data(wasDir + "data"), dataConfig(wasDir + "data_config"), tdataConfig(wasDir + "tdata/config");
	if (data.exists() && dataConfig.exists() && !QFileInfo::exists(cWorkingDir() + "data") && !QFileInfo::exists(cWorkingDir() + "data_config")) { // move to home dir
		LOG(("Copying data to home dir '%1' from '%2'").arg(cWorkingDir(), wasDir));
		if (data.copy(cWorkingDir() + "data")) {
			LOG(("Copied 'data' to home dir"));
			if (dataConfig.copy(cWorkingDir() + "data_config")) {
				LOG(("Copied 'data_config' to home dir"));
				bool tdataGood = true;
				if (tdataConfig.exists()) {
					tdataGood = false;
					QDir().mkpath(cWorkingDir() + "tdata");
					if (tdataConfig.copy(cWorkingDir() + "tdata/config")) {
						LOG(("Copied 'tdata/config' to home dir"));
						tdataGood = true;
					} else {
						LOG(("Copied 'data' and 'data_config', but could not copy 'tdata/config'!"));
					}
				}
				if (tdataGood) {
					if (data.remove()) {
						LOG(("Removed 'data'"));
					} else {
						LOG(("Could not remove 'data'"));
					}
					if (dataConfig.remove()) {
						LOG(("Removed 'data_config'"));
					} else {
						LOG(("Could not remove 'data_config'"));
					}
					if (!tdataConfig.exists() || tdataConfig.remove()) {
						LOG(("Removed 'tdata/config'"));
					} else {
						LOG(("Could not remove 'tdata/config'"));
					}
					QDir().rmdir(wasDir + "tdata");
				}
			} else {
				LOG(("Copied 'data', but could not copy 'data_config'!!"));
			}
		} else {
			LOG(("Could not copy 'data'!"));
		}
	}
}

} // namespace

void SetDebugEnabled(bool enabled) {
	DebugModeEnabled = enabled;
}

bool DebugEnabled() {
	return DebugModeEnabled;
}

bool WritingEntry() {
	return WritingEntryFlag;
}

void start() {
	Assert(LogsData == nullptr);

	auto &launcher = Core::Launcher::Instance();
	if (!launcher.checkPortableVersionFolder()) {
		return;
	}

	LogsData = new LogsDataFields();
	if (cWorkingDir().isEmpty()) {
#if (!defined Q_OS_WIN && !defined _DEBUG) || defined Q_OS_WINRT || defined OS_WIN_STORE || defined OS_MAC_STORE
		cForceWorkingDir(psAppDataPath());
#else // (!Q_OS_WIN && !_DEBUG) || Q_OS_WINRT || OS_WIN_STORE || OS_MAC_STORE
		cForceWorkingDir(cExeDir());
		const auto writable = LogsData->mainEnabled()
			? LogsData->openMain()
			: Core::CanWriteToExecutableDir();
		if (!writable) {
			cForceWorkingDir(psAppDataPath());
		}
#endif // (!Q_OS_WIN && !_DEBUG) || Q_OS_WINRT || OS_WIN_STORE || OS_MAC_STORE
	}

	if (launcher.validateCustomWorkingDir()) {
		delete LogsData;
		LogsData = new LogsDataFields();
	}

// WinRT build requires the working dir to stay the same for plugin loading.
#ifndef Q_OS_WINRT
	QDir::setCurrent(cWorkingDir());
#endif // !Q_OS_WINRT

	QDir().mkpath(cWorkingDir() + u"tdata"_q);

	launcher.workingFolderReady();
	const auto crashCatchingWarning = CrashReports::StartCatching();

	if (!LogsData->openMain()) {
		delete LogsData;
		LogsData = nullptr;
	}

	const auto canary = Core::BuildIsCanary
		? u", canary: #%1"_q.arg(Core::CanaryBuildCounter)
		: QString();
	LOG(("Launched version: %1, install beta: %2%3, debug mode: %4"
		).arg(AppVersion
		).arg(Logs::b(cInstallBetaVersion())
		).arg(canary
		).arg(Logs::b(DebugEnabled())));
	LOG(("Executable dir: %1, name: %2").arg(cExeDir(), cExeName()));
	if (!launcher.customWorkingDir()) {
		LOG(("Initial working dir: %1").arg(launcher.initialWorkingDir()));
		LOG(("Working dir: %1").arg(cWorkingDir()));
	}
	LOG(("Command line: %1").arg(
		Core::Cli::LogSummary(launcher.launchRequest())));
	if (!crashCatchingWarning.isEmpty()) {
		LOG((crashCatchingWarning));
	}

	if (!LogsData) {
		LOG(("FATAL: Could not open the startup log for writing."));
		return;
	}

#ifdef Q_OS_WIN
	if (cWorkingDir() == psAppDataPath()) { // fix old "Telegram Win (Unofficial)" version
		MoveOldDataFiles(psAppDataPathOld());
	}
#elif !defined Q_OS_MACOS && !defined _DEBUG // fix first version
	MoveOldDataFiles(launcher.initialWorkingDir());
#endif

	if (LogsData->mainEnabled() && LogsInMemory) {
		Assert(LogsInMemory != DeletedLogsInMemory);
		LogsInMemoryList list = *LogsInMemory;
		for (LogsInMemoryList::const_iterator i = list.cbegin(), e = list.cend(); i != e; ++i) {
			if (i->first == LogDataMain) {
				_logsWrite(i->first, i->second);
			}
		}
	}

	LOG(("Logs started"));
}

void finish() {
	// Background threads may still log, so the logger is never freed.
	if (LogsData) {
		LogsData->closeMain();
	}
	CrashReports::FinishCatching();
}

bool started() {
	return LogsData != 0;
}

bool instanceChecked() {
	if (!LogsData) return false;

	if (!LogsData->finishStartup()) {
		LogsBeforeSingleInstanceChecked = Logs::full();

		delete LogsData;
		LogsData = 0;
		LOG(("FATAL: Could not move logging to log.txt."));
		return false;
	}

	if (LogsInMemory) {
		Assert(LogsInMemory != DeletedLogsInMemory);
		LogsInMemoryList list = *LogsInMemory;
		for (LogsInMemoryList::const_iterator i = list.cbegin(), e = list.cend(); i != e; ++i) {
			if (i->first != LogDataMain) {
				_logsWrite(i->first, i->second);
			}
		}
	}
	if (LogsInMemory) {
		Assert(LogsInMemory != DeletedLogsInMemory);
		delete LogsInMemory;
	}
	LogsInMemory = DeletedLogsInMemory;

	DEBUG_LOG(("Debug logs started."));
	LogsBeforeSingleInstanceChecked.clear();
	return true;
}

void closeMain() {
	LOG(("Explicitly closing main log and finishing crash handlers."));
	if (LogsData) {
		LogsData->closeMain();
	}
}

void writeMain(const QString &v) {
	if (LogsData && !LogsData->mainEnabled()) {
		if (DebugEnabled() || !LogsData->instanceChecked()) {
			writeDebug(v);
		}
		return;
	}
	time_t t = time(NULL);
	struct tm tm;
	mylocaltime(&tm, &t);

	const auto msg = QString("[%1.%2.%3 %4:%5:%6] %7\n"
	).arg(tm.tm_year + 1900
	).arg(tm.tm_mon + 1, 2, 10, QChar('0')
	).arg(tm.tm_mday, 2, 10, QChar('0')
	).arg(tm.tm_hour, 2, 10, QChar('0')
	).arg(tm.tm_min, 2, 10, QChar('0')
	).arg(tm.tm_sec, 2, 10, QChar('0')
	).arg(v);
	_logsWrite(LogDataMain, msg);

	writeDebug(v);
}

void writeDebug(const QString &v) {
	const auto msg = QString("%1 %2\n").arg(_logsEntryStart(), v);
	_logsWrite(LogDataDebug, msg);

#ifdef Q_OS_WIN
	//OutputDebugString(reinterpret_cast<const wchar_t *>(msg.utf16()));
#elif defined Q_OS_MACOS
	//objc_outputDebugString(msg);
#elif defined _DEBUG
	//std::cout << msg.toUtf8().constData();
#endif
}

void writeMtp(int32 dc, const QString &v) {
	const auto expanded = [&] {
		const auto bare = MTP::isTemporaryDcId(dc)
			? MTP::getRealIdFromTemporaryDcId(dc)
			: MTP::BareDcId(dc);
		const auto base = (MTP::isTemporaryDcId(dc) ? "temporary_" : "")
			+ QString::number(bare);
		const auto shift = MTP::GetDcIdShift(dc);
		if (shift == 0) {
			return base + "_main";
		} else if (shift == MTP::kExportDcShift) {
			return base + "_export";
		} else if (shift == MTP::kExportMediaDcShift) {
			return base + "_export_download";
		} else if (shift == MTP::kConfigDcShift) {
			return base + "_config_enumeration";
		} else if (shift == MTP::kLogoutDcShift) {
			return base + "_logout_guest";
		} else if (shift == MTP::kUpdaterDcShift) {
			return base + "_download_update";
		} else if (shift == MTP::kGroupCallStreamDcShift) {
			return base + "_stream";
		} else if (shift == MTP::kToncenterDcShift) {
			return base + "_toncenter";
		} else if (shift == MTP::kWalletShareDcShift) {
			return base + "_wallet_share";
		} else if (MTP::isDownloadDcId(dc)) {
			const auto index = shift - MTP::kBaseDownloadDcShift;
			return base + "_download" + QString::number(index);
		} else if (MTP::isUploadDcId(dc)) {
			const auto index = shift - MTP::kBaseUploadDcShift;
			return base + "_upload" + QString::number(index);
		} else if (shift >= MTP::kDestroyKeyStartDcShift) {
			const auto index = shift - MTP::kDestroyKeyStartDcShift;
			return base + "_key_destroyer" + QString::number(index);
		}
		return base + "_unknown" + QString::number(shift);
	}();
	const auto msg = _logsEntryStart()
		+ u" (dc:%1) "_q.arg(expanded)
		+ v
		+ '\n';
	_logsWrite(LogDataMtp, msg);
}

QString full() {
	if (LogsData) {
		return LogsData->full();
	}
	if (!LogsInMemory || LogsInMemory == DeletedLogsInMemory) {
		return LogsBeforeSingleInstanceChecked;
	}

	int32 size = LogsBeforeSingleInstanceChecked.size();
	for (LogsInMemoryList::const_iterator i = LogsInMemory->cbegin(), e = LogsInMemory->cend(); i != e; ++i) {
		if (i->first == LogDataMain) {
			size += i->second.size();
		}
	}
	QString result;
	result.reserve(size);
	if (!LogsBeforeSingleInstanceChecked.isEmpty()) {
		result.append(LogsBeforeSingleInstanceChecked);
	}
	for (LogsInMemoryList::const_iterator i = LogsInMemory->cbegin(), e = LogsInMemory->cend(); i != e; ++i) {
		if (i->first == LogDataMain) {
			result += i->second;
		}
	}
	return result;
}

} // namespace Logs
