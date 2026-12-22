/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "core/sandbox.h"

#include "base/platform/base_platform_info.h"
#include "base/platform/base_platform_process.h"
#include "base/invoke_queued.h"
#include "base/options.h"
#include "chat_helpers/stickers_emoji_image_loader.h"
#include "core/application.h"
#include "core/core_syntax_highlighting.h"
#include "core/crash_report_window.h"
#include "core/crash_reports.h"
#include "core/deadlock_detector.h"
#include "core/external_control.h"
#include "core/launcher.h"
#include "core/local_url_handlers.h"
#include "core/update_checker.h"
#include "platform/platform_specific.h"
#include "tgw/tgw_runtime.h"
#include "ui/style/style_core_palette.h"
#include "ui/window_palette.h"
#include "window/notifications_manager.h"
#include "window/window_controller.h"

#ifdef Q_OS_MACOS
#include "platform/mac/global_menu_mac.h"
#endif // Q_OS_MACOS

#include <QtCore/QLockFile>
#include <QtGui/QScreen>
#include <QtGui/QSessionManager>

namespace Core {
namespace {

constexpr auto kLocalClientBufferLimit = 1024 * 1024;

base::options::toggle OptionDeadlockDetector({
	.id = kOptionDeadlockDetector,
	.name = "Deadlock Detector",
	.description = "Check once every 30 seconds that main thread is still responsive.",
});

constexpr auto kCleanupIpcTimeout = 10 * crl::time(1000);
constexpr auto kCleanupQuitTimeout = 30 * crl::time(1000);

[[nodiscard]] QChar HexDigit(ushort value) {
	value &= 0x000F;
	return QChar::fromLatin1((value >= 10) ? ('a' + (value - 10)) : ('0' + value));
}

[[nodiscard]] ushort HexDigitValue(QChar ch) {
	const auto code = ch.unicode();
	return ((code >= uchar('a'))
		? (code - uchar('a') + 10)
		: (code - uchar('0'))) & 0x000F;
}

[[nodiscard]] QString EscapeTo7bit(const QString &value) {
	auto result = QString();
	result.reserve(value.size() * 2);
	for (const auto ch : value) {
		const auto code = ch.unicode();
		if (code < 32
			|| code > 127
			|| ch == QChar('%')
			|| ch == QChar(';')) {
			result.append('%');
			result.append(HexDigit(code >> 12));
			result.append(HexDigit(code >> 8));
			result.append(HexDigit(code >> 4));
			result.append(HexDigit(code));
		} else {
			result.append(ch);
		}
	}
	return result;
}

[[nodiscard]] QString EscapeFrom7bit(const QString &value) {
	auto result = QString();
	result.reserve(value.size());
	for (auto i = 0; i != value.size(); ++i) {
		const auto ch = value.at(i);
		if (ch == QChar('%') && (i + 4 < value.size())) {
			result.append(QChar(ushort(
				(HexDigitValue(value.at(i + 1)) << 12)
				| (HexDigitValue(value.at(i + 2)) << 8)
				| (HexDigitValue(value.at(i + 3)) << 4)
				| HexDigitValue(value.at(i + 4)))));
			i += 4;
		} else {
			result.append(ch);
		}
	}
	return result;
}

[[nodiscard]] bool IsHelperExitPrevent() {
	const auto retry = Sandbox::QuitWhenStarted;
	return Tgw::Runtime::IsExitPrevent(retry)
		|| IsSyntaxHighlightingExitPrevent(retry)
		|| (IsAppLaunched()
			&& App().emojiImages().preventExit(retry));
}

} // namespace

const char kOptionDeadlockDetector[] = "deadlock-detector";

bool Sandbox::QuitOnStartRequested = false;

Sandbox::Sandbox(int &argc, char **argv)
: QApplication(argc, argv)
, _mainThreadId(QThread::currentThreadId()) {
#ifdef Q_OS_MACOS
	Platform::CreateGlobalMenu();
#endif // Q_OS_MACOS
}

int Sandbox::start(Cli::Activation activation) {
	_activation = std::move(activation);
	{
		const auto d = QFile::encodeName(QDir(cWorkingDir()).absolutePath());
		char h[33] = { 0 };
		hashMd5Hex(d.constData(), d.size(), h);
		_localServerName = Platform::SingleInstanceLocalServerName(h);
	}

	const auto &launch = Launcher::Instance().launchRequest();
	if (std::holds_alternative<Cli::Cleanup>(launch.action)) {
		const auto result = stopRunningInstance();
		psCleanup();
		closeApplication();
		return result;
	}

	if (!Core::UpdaterDisabled()) {
		_updateChecker = std::make_unique<Core::UpdateChecker>();
	}

	{
		const auto d = QFile::encodeName(cExeDir() + cExeName());
		QByteArray h;
		h.resize(32);
		hashMd5Hex(d.constData(), d.size(), h.data());
		_lockFile = std::make_unique<QLockFile>(QDir::tempPath() + '/' + h + '-' + cGUIDStr());
		_lockFile->setStaleLockTime(0);
		if (!_lockFile->tryLock()
			&& Launcher::Instance().customWorkingDir()) {
			// On Windows, QLockFile has problems detecting a stale lock
			// if the machine's hostname contains characters outside the US-ASCII character set.
			if constexpr (Platform::IsWindows()) {
				// QLockFile::removeStaleLockFile returns false on Windows,
				// when the application owning the lock is still running.
				if (!_lockFile->removeStaleLockFile()) {
					gManyInstance = true;
				}
			} else {
				gManyInstance = true;
			}
		}
	}

#if defined Q_OS_LINUX && QT_VERSION >= QT_VERSION_CHECK(6, 2, 0)
	_localServer.setSocketOptions(QLocalServer::AbstractNamespaceOption);
	_localSocket.setSocketOptions(QLocalSocket::AbstractNamespaceOption);
#endif // Q_OS_LINUX && Qt >= 6.2.0

	connect(
		&_localSocket,
		&QLocalSocket::connected,
		[=] { socketConnected(); });
	connect(
		&_localSocket,
		&QLocalSocket::disconnected,
		[=] { socketDisconnected(); });
	connect(
		&_localSocket,
		&QLocalSocket::errorOccurred,
		[=](QLocalSocket::LocalSocketError error) { socketError(error); });
	connect(
		&_localSocket,
		&QLocalSocket::bytesWritten,
		[=](qint64 bytes) { socketWritten(bytes); });
	connect(
		&_localSocket,
		&QLocalSocket::readyRead,
		[=] { socketReading(); });
	connect(
		&_localServer,
		&QLocalServer::newConnection,
		[=] { newInstanceConnected(); });

	crl::on_main(this, [=] { checkForQuit(); });
	connect(this, &QCoreApplication::aboutToQuit, [=] {
		customEnterFromEventLoop([&] {
			closeApplication();
		});
	});

	// https://github.com/telegramdesktop/tdesktop/issues/948
	// and https://github.com/telegramdesktop/tdesktop/issues/5022
	connect(this, &QGuiApplication::saveStateRequest, [](auto &manager) {
		manager.setRestartHint(QSessionManager::RestartNever);
	});

	LOG(("Connecting local socket to %1...").arg(_localServerName));
	_localSocket.connectToServer(_localServerName);

	if (QuitOnStartRequested) {
		closeApplication();
		return 0;
	}
	_started = true;
	return exec();
}

int Sandbox::stopRunningInstance() {
	LOG(("Cleanup: connecting to %1...").arg(_localServerName));
	_localSocket.connectToServer(_localServerName);
	if (!_localSocket.waitForConnected(int(kCleanupIpcTimeout))) {
		if (_localSocket.error() == QLocalSocket::ServerNotFoundError) {
			LOG(("Cleanup: no running instance found."));
			return 0;
		}
		LOG(("Cleanup: connect error %1.").arg(_localSocket.error()));
		return 1;
	}
	if (!Platform::LocalSocketPeerAllowed(_localSocket.socketDescriptor())) {
		LOG(("Cleanup: untrusted socket peer."));
		return 1;
	}
	_localSocket.write("CMD:quit;");
	if (!_localSocket.waitForBytesWritten(int(kCleanupIpcTimeout))) {
		LOG(("Cleanup: could not send the quit command."));
		return 1;
	}
	auto response = QByteArray();
	const auto deadline = crl::now() + kCleanupIpcTimeout;
	while (!response.contains(';')) {
		const auto timeout = deadline - crl::now();
		if (timeout <= 0 || !_localSocket.waitForReadyRead(int(timeout))) {
			LOG(("Cleanup: no response to the quit command."));
			return 1;
		}
		response.append(_localSocket.readAll());
	}
	const auto match = QRegularExpression(u"RES:(\\d+)_(\\d+);"_q).match(
		QString::fromLatin1(response));
	if (!match.hasMatch()) {
		LOG(("Cleanup: bad response to the quit command."));
		return 1;
	}
	const auto processId = match.capturedView(1).toULongLong();
	LOG(("Cleanup: waiting for process %1 to quit...").arg(processId));
	if (!Platform::WaitForProcessExit(processId, kCleanupQuitTimeout)) {
		LOG(("Cleanup: the process did not quit in time."));
		return 1;
	}
	LOG(("Cleanup: the running instance quit."));
	return 0;
}

void Sandbox::QuitWhenStarted() {
	if (!QApplication::instance() || !Instance()._started) {
		QuitOnStartRequested = true;
	} else if (!IsHelperExitPrevent()) {
		// WHY: quit() on macOS since Qt 6.0 routes through [NSApp terminate:],
		// and since Qt 6.7 even exit() emits aboutToQuit synchronously, which
		// destroys windows mid-dispatch. So exit(0), deferred one loop tick.
		InvokeQueued(&Instance(), [] {
			if (!IsHelperExitPrevent()) {
				QCoreApplication::exit(0);
			}
		});
	}
}

void Sandbox::launchApplication() {
	InvokeQueued(this, [=] {
		if (Quitting()) {
			quit();
			return;
		} else if (_application) {
			return;
		}
		setupScreenScale();

		rpl::single(
			rpl::empty
		) | rpl::then(
			OptionDeadlockDetector.changes()
		) | rpl::on_next([=] {
			using DeadlockDetector::PingThread;
			// The test agent always wants a stuck main thread to crash with a
			// report instead of hanging silently, so force it on for -testagent.
			const auto &launch = Launcher::Instance().launchRequest();
			_deadlockDetector = (OptionDeadlockDetector.value()
				|| launch.options.testAgent)
				? std::make_unique<PingThread>(this)
				: nullptr;
		}, _lifetime);

		_application = std::make_unique<Application>(_activation);

		// Ideally this should go to constructor.
		// But we want to catch all native events and Application installs
		// its own filter that can filter out some of them. So we install
		// our filter after the Application constructor installs his.
		installNativeEventFilter(this);

		_application->run();
	});
}

void Sandbox::setupScreenScale() {
	const auto ratio = devicePixelRatio();
	LOG(("Global devicePixelRatio: %1").arg(ratio));
	const auto logEnv = [](const char *name) {
		const auto value = qEnvironmentVariable(name);
		if (!value.isEmpty()) {
			LOG(("%1: %2").arg(name, value));
		}
	};
	logEnv("QT_DEVICE_PIXEL_RATIO");
	logEnv("QT_AUTO_SCREEN_SCALE_FACTOR");
	logEnv("QT_ENABLE_HIGHDPI_SCALING");
	logEnv("QT_SCALE_FACTOR");
	logEnv("QT_SCREEN_SCALE_FACTORS");
	logEnv("QT_SCALE_FACTOR_ROUNDING_POLICY");
	logEnv("QT_DPI_ADJUSTMENT_POLICY");
	logEnv("QT_USE_PHYSICAL_DPI");
	logEnv("QT_FONT_DPI");

	const auto useRatio = std::clamp(int(std::ceil(ratio)), 1, 3);
	style::SetDevicePixelRatio(useRatio);

	const auto screen = Sandbox::primaryScreen();
	const auto dpi = screen->logicalDotsPerInch();
	const auto base = style::BaseDpi();
	const auto screenScaleExact = dpi / base;
	const auto screenScale = int(base::SafeRound(screenScaleExact * 20)) * 5;
	LOG(("Primary screen DPI: %1, Base: %2.").arg(dpi).arg(base));
	LOG(("Computed screen scale: %1").arg(screenScale));
	if (Platform::IsMac()) {
		// 110% for Retina screens by default.
		cSetScreenScale((useRatio == 2) ? 110 : style::kScaleDefault);
	} else {
		cSetScreenScale(std::clamp(
			screenScale,
			style::kScaleMin,
			style::MaxScaleForRatio(useRatio)));
	}
	LOG(("DevicePixelRatio: %1").arg(useRatio));
	LOG(("ScreenScale: %1").arg(cScreenScale()));
}

Sandbox::~Sandbox() {
#ifdef Q_OS_MACOS
	Platform::DestroyGlobalMenu();
#endif // Q_OS_MACOS
}

bool Sandbox::event(QEvent *e) {
	if (e->type() == QEvent::Quit) {
		if (!Quitting()) {
			Quit(QuitReason::QtQuitEvent);
		} else if (!IsHelperExitPrevent()) {
			return QCoreApplication::event(e);
		}
		e->ignore();
		return false;
	} else if (e->type() == QEvent::Close) {
		Quit();
	} else if (e->type() == DeadlockDetector::PingPongEvent::Type()) {
		postEvent(
			static_cast<DeadlockDetector::PingPongEvent*>(e)->sender(),
			new DeadlockDetector::PingPongEvent(this));
	}
	return QApplication::event(e);
}

void Sandbox::socketConnected() {
	if (!Platform::LocalSocketPeerAllowed(_localSocket.socketDescriptor())) {
		LOG(("Socket %1 has an untrusted peer, quitting..."
			).arg(_localServerName));
		_localSocket.disconnectFromServer();
		return Quit();
	}
	LOG(("Socket connected, this is not the first application instance, sending show command..."));
	_secondInstance = true;

	QString commands;
	if (qEnvironmentVariableIsSet("XDG_ACTIVATION_TOKEN")) {
		commands += u"XDG_ACTIVATION_TOKEN:"_q + qgetenv("XDG_ACTIVATION_TOKEN").toBase64() + ';';
	}
	for (const auto &url : _activation.urls) {
		commands += u"OPEN:"_q
			+ EscapeTo7bit(url.toString(QUrl::FullyEncoded))
			+ ';';
	}
	const auto &launch = Launcher::Instance().launchRequest();
	if (std::holds_alternative<Cli::Quit>(launch.action)) {
		commands += u"CMD:quit;"_q;
	} else if (_activation.urls.isEmpty()) {
		commands += u"CMD:show;"_q;
	}

	DEBUG_LOG(("Sandbox Info: writing commands %1").arg(commands));
	_localSocket.write(commands.toLatin1());
}

void Sandbox::socketWritten(qint64/* bytes*/) {
	if (_localSocket.state() != QLocalSocket::ConnectedState) {
		LOG(("Socket is not connected %1").arg(_localSocket.state()));
		return;
	}
	if (_localSocket.bytesToWrite()) {
		return;
	}
	LOG(("Show command written, waiting response..."));
}

void Sandbox::socketReading() {
	if (_localSocket.state() != QLocalSocket::ConnectedState) {
		LOG(("Socket is not connected %1").arg(_localSocket.state()));
		return;
	}
	_localSocketReadData.append(_localSocket.readAll());
	const auto m = QRegularExpression(u"RES:(\\d+)_(\\d+);"_q).match(
		_localSocketReadData);
	if (!m.hasMatch()) {
		return;
	}
	const auto processId = m.capturedView(1).toULongLong();
	const auto windowId = m.capturedView(2).toULongLong();
	if (windowId) {
		Platform::ActivateOtherProcess(processId, windowId);
	}
	LOG(("Show command response received, processId = %1, windowId = %2, "
		"activating and quitting..."
		).arg(processId
		).arg(windowId));
	return Quit();
}

void Sandbox::socketError(QLocalSocket::LocalSocketError e) {
	if (Quitting()) return;

	if (_secondInstance) {
		LOG(("Could not write show command, error %1, quitting...").arg(e));
		return Quit();
	}

	const auto &launch = Launcher::Instance().launchRequest();
	if (std::holds_alternative<Cli::Quit>(launch.action)) {
		return Quit();
	}

	if (e == QLocalSocket::ServerNotFoundError) {
		LOG(("This is the only instance of Telegram, starting server and app..."));
	} else {
		LOG(("Socket connect error %1, starting server and app...").arg(e));
	}
	_localSocket.close();

	// Local server does not work in WinRT build.
#ifndef Q_OS_WINRT
	psCheckLocalSocket(_localServerName);

	if (!_localServer.listen(_localServerName)) {
		LOG(("Failed to start listening to %1 server: %2").arg(_localServerName, _localServer.errorString()));
		return Quit();
	}
#endif // !Q_OS_WINRT

	if (!Core::UpdaterDisabled()
		&& !launch.options.noUpdate
		&& Core::checkReadyUpdate()) {
		cSetRestartingUpdate(true);
		DEBUG_LOG(("Sandbox Info: installing update instead of starting app..."));
		return Quit();
	}

	singleInstanceChecked();
}

void Sandbox::singleInstanceChecked() {
	if (cManyInstance()) {
		LOG(("App Info: Detected another instance"));
	}

	refreshGlobalProxy();
	if (!Logs::started() || !Logs::instanceChecked()) {
		new NotStartedWindow();
		return;
	}
	const auto result = CrashReports::Start();
	v::match(result, [&](CrashReports::Status status) {
		if (status == CrashReports::CantOpen) {
			new NotStartedWindow();
		} else {
			launchApplication();
		}
	}, [&](const QByteArray &crashdump) {
		// If crash dump is empty with that status it means that we
		// didn't close the application properly. Just ignore for now.
		if (crashdump.isEmpty()) {
			if (CrashReports::Restart() == CrashReports::CantOpen) {
				new NotStartedWindow();
			} else {
				launchApplication();
			}
			return;
		}
		_lastCrashDump = crashdump;
		auto window = new LastCrashedWindow(
			_lastCrashDump,
			[=] { launchApplication(); });
		window->proxyChanges(
		) | rpl::on_next([=](MTP::ProxyData &&proxy) {
			_sandboxProxy = std::move(proxy);
			refreshGlobalProxy();
		}, window->lifetime());
	});
}

void Sandbox::socketDisconnected() {
	if (_secondInstance) {
		DEBUG_LOG(("Sandbox Error: socket disconnected before command response received, quitting..."));
		return Quit();
	}
}

void Sandbox::newInstanceConnected() {
	DEBUG_LOG(("Sandbox Info: new local socket connected"));
	for (auto client = _localServer.nextPendingConnection(); client; client = _localServer.nextPendingConnection()) {
		if (!Platform::LocalSocketPeerAllowed(client->socketDescriptor())) {
			LOG(("Sandbox Warning: local socket client of another user "
				"rejected."));
			client->close();
			client->deleteLater();
			continue;
		}
		_localClients.push_back(LocalClient{ .socket = client });
		connect(
			client,
			&QLocalSocket::readyRead,
			[=] { readClients(); });
		connect(
			client,
			&QLocalSocket::disconnected,
			[=] { removeClients(); });
	}
}

void Sandbox::readClients() {
	// This method can be called before Application is constructed.

	// execExternal() may run a nested event loop (X11 window activation),
	// where _localClients is changed, so iterate a copy of the sockets.
	const auto sockets = _localClients
		| ranges::views::transform(&LocalClient::socket)
		| ranges::to_vector;
	const auto findClient = [&](QLocalSocket *socket) -> LocalClient* {
		const auto i = ranges::find(
			_localClients,
			socket,
			&LocalClient::socket);
		return (i != _localClients.end()) ? &*i : nullptr;
	};
	QList<QUrl> startUrls;
	struct Reply {
		QLocalSocket *socket = nullptr;
		bool activationRequired = false;
	};
	auto replies = std::vector<Reply>();
	for (const auto socket : sockets) {
		const auto client = findClient(socket);
		if (!client) {
			continue;
		}
		client->buffer.append(socket->readAll());
		if (client->buffer.size() > kLocalClientBufferLimit) {
			LOG(("Sandbox Error: local socket client buffer overflow."));
			client->buffer.clear();
			socket->abort(); // emits disconnected, so client is gone now
			continue;
		}
		if (client->buffer.size()) {
			QString cmds(QString::fromLatin1(client->buffer));
			int32 from = 0, l = cmds.length();
			auto records = QStringList();
			for (int32 to = cmds.indexOf(QChar(';'), from); to >= from; to = (from < l) ? cmds.indexOf(QChar(';'), from) : -1) {
				records.push_back(cmds.mid(from, to - from));
				from = to + 1;
			}
			if (from > 0) {
				client->buffer = client->buffer.mid(from);
			}
			const auto externalUrlWas = client->externalUrlReceived;
			auto hasOpen = false;
			for (const auto &cmd : records) {
				if (cmd.startsWith(u"OPEN:"_q)) {
					hasOpen = true;
					break;
				}
			}
			auto urls = QList<QUrl>();
			for (const auto &cmd : records) {
				if (cmd.startsWith(u"CMD:"_q)) {
					if (hasOpen) {
						continue;
					}
					const auto processId = QApplication::applicationPid();
					const auto windowId = execExternal(cmd.mid(4));
					const auto response = u"RES:%1_%2;"_q.arg(processId).arg(windowId).toLatin1();
					socket->write(response.data(), response.size());
				} else if (cmd.startsWith(u"XDG_ACTIVATION_TOKEN:"_q)) {
					qputenv("XDG_ACTIVATION_TOKEN", QByteArray::fromBase64(cmd.mid(21).toLatin1()));
				} else if (cmd.startsWith(u"OPEN:"_q)) {
					urls.append(EscapeFrom7bit(cmd.mid(5)).mid(0, 8192));
				} else if (cmd.startsWith(u"CTRL:"_q)) {
					if (hasOpen) {
						continue;
					}
					const auto payload = HandleExternalControl(cmd.mid(5));
					const auto response = QByteArray("DATA:")
						+ payload.toBase64()
						+ ';';
					socket->write(response);
				} else {
					LOG(("Sandbox Error: unknown command %1 passed in local socket").arg(cmd));
				}
			}
			// A link launch carries a single non-file url and a send-files
			// launch carries only local paths, so a connection mixing both
			// means the sender failed to escape the record separator and a
			// crafted url smuggled extra records. Once such a connection
			// shows a non-file url its local paths are dropped for good.
			// A nested readClients() could have set the flag meanwhile.
			const auto alive = findClient(socket);
			auto externalUrlReceived = externalUrlWas
				|| (alive && alive->externalUrlReceived);
			for (const auto &url : urls) {
				if (!url.isLocalFile()) {
					externalUrlReceived = true;
				}
			}
			if (alive) {
				alive->externalUrlReceived = externalUrlReceived;
			}
			auto activationRequired = false;
			for (const auto &url : urls) {
				if (externalUrlReceived && url.isLocalFile()) {
					LOG(("Sandbox Warning: local file dropped, "
						"the same launch carries an external url: %1"
						).arg(url.toString()));
					continue;
				}
				startUrls.append(url);
				if (!activationRequired) {
					// WHY: without Application the passcode state is unknown.
					activationRequired = !Core::IsAppLaunched()
						|| StartUrlRequiresActivate(url.toString());
				}
			}
			replies.push_back({ socket, activationRequired });
		}
	}
	_activation.urls << base::take(startUrls);
	const auto activated = _application
		? _application->checkStartUrlsActivating()
		: QPointer<QWidget>();
	auto windowId = std::optional<uint64>();
	const auto activate = [&] {
		if (!windowId) {
			if (const auto window = activated.data()) {
				windowId = Platform::ActivationWindowId(window);
				base::Platform::ActivateThisProcessWindow(window->winId());
			} else {
				windowId = execExternal("show");
			}
		}
		return *windowId;
	};
	const auto processId = QApplication::applicationPid();
	for (const auto &reply : replies) {
		if (!findClient(reply.socket)) {
			continue;
		}
		const auto id = reply.activationRequired ? activate() : 0;
		const auto response = u"RES:%1_%2;"_q.arg(processId).arg(id).toLatin1();
		reply.socket->write(response.data(), response.size());
	}
}

void Sandbox::removeClients() {
	DEBUG_LOG(("Sandbox Info: remove clients slot called, clients %1"
		).arg(_localClients.size()));
	for (auto i = _localClients.begin(), e = _localClients.end(); i != e;) {
		if (i->socket->state() != QLocalSocket::ConnectedState) {
			DEBUG_LOG(("Sandbox Info: removing client"));
			i = _localClients.erase(i);
			e = _localClients.end();
		} else {
			++i;
		}
	}
}

void Sandbox::checkForQuit() {
	if (Quitting()) {
		quit();
	}
}

void Sandbox::refreshGlobalProxy() {
	const auto proxy = !Core::IsAppLaunched()
		? _sandboxProxy
		: Core::App().settings().proxy().isEnabled()
		? Core::App().settings().proxy().selected()
		: MTP::ProxyData();
	if (proxy.type == MTP::ProxyData::Type::Socks5
		|| proxy.type == MTP::ProxyData::Type::Http) {
		QNetworkProxy::setApplicationProxy(
			MTP::ToNetworkProxy(MTP::ToDirectIpProxy(proxy)));
	} else if (!Core::IsAppLaunched()
		|| Core::App().settings().proxy().isSystem()) {
		QNetworkProxyFactory::setUseSystemConfiguration(true);
	} else {
		QNetworkProxy::setApplicationProxy(QNetworkProxy::NoProxy);
	}
}

void Sandbox::checkForEmptyLoopNestingLevel() {
	// _loopNestingLevel == _eventNestingLevel means that we had a
	// native event in a nesting loop that didn't get a notify() call
	// after. That means we already have exited the nesting loop and
	// there must not be any postponed calls with that nesting level.
	if (_loopNestingLevel == _eventNestingLevel) {
		Assert(_postponedCallsDeferred
			|| _postponedCalls.empty()
			|| _postponedCalls.back().loopNestingLevel < _loopNestingLevel);
		Assert(!_previousLoopNestingLevels.empty());

		_loopNestingLevel = _previousLoopNestingLevels.back();
		_previousLoopNestingLevels.pop_back();
	}
}

void Sandbox::postponeCall(FnMut<void()> &&callable) {
	Expects(callable != nullptr);
	Expects(_eventNestingLevel >= _loopNestingLevel);

	checkForEmptyLoopNestingLevel();
	_postponedCalls.push_back({
		_loopNestingLevel,
		std::move(callable)
	});
}

void Sandbox::incrementEventNestingLevel() {
	++_eventNestingLevel;
}

void Sandbox::decrementEventNestingLevel() {
	Expects(_eventNestingLevel >= _loopNestingLevel);

	if (_eventNestingLevel == _loopNestingLevel) {
		_loopNestingLevel = _previousLoopNestingLevels.back();
		_previousLoopNestingLevels.pop_back();
	}
	const auto processTillLevel = _eventNestingLevel - 1;
	processPostponedCalls(processTillLevel);
	checkForEmptyLoopNestingLevel();
	_eventNestingLevel = processTillLevel;

	Ensures(_eventNestingLevel >= _loopNestingLevel);
}

void Sandbox::registerEnterFromEventLoop() {
	Expects(_eventNestingLevel >= _loopNestingLevel);

	if (_eventNestingLevel > _loopNestingLevel) {
		_previousLoopNestingLevels.push_back(_loopNestingLevel);
		_loopNestingLevel = _eventNestingLevel;
	}
}

bool Sandbox::notify(QObject *receiver, QEvent *e) {
	if (QThread::currentThreadId() != _mainThreadId) {
		return QApplication::notify(receiver, e);
	}
	if (e->type() == QEvent::ApplicationDeactivate
		&& Test::KeepPopupsOnDeactivate()) {
		return true;
	}

	const auto wrap = createEventNestingLevel();
	if (e->type() == QEvent::UpdateRequest) {
		const auto weak = QPointer<QObject>(receiver);
		_widgetUpdateRequests.fire({});
		// WHY: main queue tasks drained above entered from the event loop at
		// this level, else paint events below would run postponed calls
		// right after themselves, while Qt still uses the painted widget.
		checkForEmptyLoopNestingLevel();
		if (!weak) {
			return true;
		}
	}
	if (e->type() == QEvent::Paint
		&& Ui::HasWindowPalettes()
		&& receiver->isWidgetType()) {
		// WHY: stock widgets read the one main palette at paint, so a window
		// with its own palette gets it swapped into the main palette's slots
		// for exactly the duration of each of its widgets' paint events.
		const auto scope = style::main_palette::Override(
			Ui::WindowPaletteFor(static_cast<QWidget*>(receiver)));
		return QApplication::notify(receiver, e);
	}
	return QApplication::notify(receiver, e);
}

void Sandbox::processPostponedCalls(int level) {
	if (_postponedCallsDeferred) {
		return;
	}
	while (!_postponedCalls.empty()) {
		auto &last = _postponedCalls.back();
		if (last.loopNestingLevel != level) {
			break;
		}
		auto taken = std::move(last);
		_postponedCalls.pop_back();
		taken.callable();
	}
}

void Sandbox::drainPostponedCalls() {
	Expects(QThread::currentThreadId() == _mainThreadId);

	if (!Launcher::Instance().launchRequest().options.testAgent) {
		return;
	}
	const auto wasDeferred = std::exchange(_postponedCallsDeferred, true);
	const auto guard = gsl::finally([&] {
		_postponedCallsDeferred = wasDeferred;
	});
	while (!_postponedCalls.empty()) {
		auto taken = std::move(_postponedCalls.back());
		_postponedCalls.pop_back();
		taken.callable();
	}
}

void Sandbox::setPostponedCallsDeferred(bool deferred) {
	Expects(QThread::currentThreadId() == _mainThreadId);

	if (!Launcher::Instance().launchRequest().options.testAgent) {
		return;
	}
	_postponedCallsDeferred = deferred;
}

bool Sandbox::nativeEventFilter(
		const QByteArray &eventType,
		void *message,
		native_event_filter_result *result) {
	registerEnterFromEventLoop();
	return false;
}

rpl::producer<> Sandbox::widgetUpdateRequests() const {
	return _widgetUpdateRequests.events();
}

MTP::ProxyData Sandbox::sandboxProxy() const {
	return _sandboxProxy;
}

void Sandbox::closeApplication() {
	if (CurrentLaunchState() == LaunchState::QuitProcessed) {
		return;
	}
	SetLaunchState(LaunchState::QuitProcessed);

	_application = nullptr;

	_localServer.close();
	for (const auto &localClient : base::take(_localClients)) {
		localClient.socket->close();
	}
	_localClients.clear();

	_localSocket.close();

	_updateChecker = nullptr;
}

uint64 Sandbox::execExternal(const QString &cmd) {
	DEBUG_LOG(("Sandbox Info: executing external command '%1'").arg(cmd));
	if (cmd == "show") {
		if (Core::IsAppLaunched() && Core::App().activePrimaryWindow()) {
			const auto window = Core::App().activePrimaryWindow();
			window->activate();
			return Platform::ActivationWindowId(window->widget());
		} else if (const auto window = PreLaunchWindow::instance()) {
			window->activate();
			return Platform::ActivationWindowId(window);
		}
	} else if (cmd == "quit") {
		Quit();
	}
	return 0;
}

} // namespace Core

namespace crl {

rpl::producer<> on_main_update_requests() {
	return Core::Sandbox::Instance().widgetUpdateRequests();
}

} // namespace crl
