/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "core/sandbox.h"

#include "base/platform/base_platform_info.h"
#include "base/platform/base_platform_process.h"
#include "base/call_delayed.h"
#include "base/invoke_queued.h"
#include "base/options.h"
#include "chat_helpers/stickers_emoji_image_loader.h"
#include "core/cli/cli_output.h"
#include "core/control/external_control.h"
#include "core/application.h"
#include "core/core_syntax_highlighting.h"
#include "core/crash_report_window.h"
#include "core/crash_reports.h"
#include "core/deadlock_detector.h"
#include "core/launcher.h"
#include "core/local_url_handlers.h"
#include "core/update_checker.h"
#include "platform/platform_specific.h"
#include "storage/storage_secret_chat_context.h"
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

#ifndef DESKTOP_APP_DISABLE_PRIVATE_QT_API
#include <private/qdnd_p.h>
#endif // !DESKTOP_APP_DISABLE_PRIVATE_QT_API

namespace Core {
namespace {

base::options::toggle OptionDeadlockDetector({
	.id = kOptionDeadlockDetector,
	.name = "Deadlock Detector",
	.description = "Check once every 30 seconds that main thread is still responsive.",
});

constexpr auto kIpcTimeout = 10 * crl::time(1000);
constexpr auto kCleanupQuitTimeout = 30 * crl::time(1000);

[[nodiscard]] bool IsHelperExitPrevent() {
	const auto retry = Sandbox::QuitWhenStarted;
	return Tgw::Runtime::IsExitPrevent(retry)
		|| Storage::SecretChatContext::PreventExit(retry)
		|| IsSyntaxHighlightingExitPrevent(retry)
		|| (IsAppLaunched()
			&& App().emojiImages().preventExit(retry));
}

} // namespace

const char kOptionDeadlockDetector[] = "deadlock-detector";

QString Cli::ServerName(const QString &directory, QLocalSocket &socket) {
#ifdef Q_OS_LINUX
	socket.setSocketOptions(QLocalSocket::AbstractNamespaceOption);
#endif // Q_OS_LINUX
	const auto path = QFile::encodeName(QDir(directory).absolutePath());
	char hash[33] = {};
	hashMd5Hex(path.constData(), path.size(), hash);
	return Platform::SingleInstanceLocalServerName(hash);
}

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
	_localSocket.setReadBufferSize(Cli::kMaxReplySize);
	_localServerName = Cli::ServerName(cWorkingDir(), _localSocket);

	const auto &launch = Launcher::Instance().launchRequest();
	if (std::holds_alternative<Cli::Cleanup>(launch.action)) {
		const auto result = stopRunningInstance();
		psCleanup();
		closeApplication();
		return result;
	}

	const auto quit = std::holds_alternative<Cli::Quit>(launch.action);
	if (!Core::UpdaterDisabled() && !quit) {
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

#ifdef Q_OS_LINUX
	_localServer.setSocketOptions(QLocalServer::AbstractNamespaceOption);
#endif // Q_OS_LINUX

	connect(
		&_localSocket,
		&QLocalSocket::connected,
		[=] { sendLaunchRequest(); });
	connect(
		&_localSocket,
		&QLocalSocket::disconnected,
		[=] {
			finishForwarding(
				u"Running instance disconnected without a reply."_q);
		});
	connect(
		&_localSocket,
		&QLocalSocket::errorOccurred,
		[=] { socketError(); });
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
		return _forwardingError;
	}
	_started = true;
	const auto result = exec();
	return _forwardingError ? _forwardingError : result;
}

int Sandbox::stopRunningInstance() {
	LOG(("Cleanup: connecting to %1...").arg(_localServerName));
	_localSocket.connectToServer(_localServerName);
	if (!_localSocket.waitForConnected(int(kIpcTimeout))) {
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
	if (!_localSocket.waitForBytesWritten(int(kIpcTimeout))) {
		LOG(("Cleanup: could not send the quit command."));
		return 1;
	}
	auto response = QByteArray();
	auto result = Cli::ReplyResult();
	const auto deadline = crl::now() + kIpcTimeout;
	while (std::holds_alternative<Cli::Incomplete>(result)) {
		const auto timeout = deadline - crl::now();
		if (timeout <= 0
			|| (!_localSocket.bytesAvailable()
				&& !_localSocket.waitForReadyRead(int(timeout)))) {
			LOG(("Cleanup: no response to the quit command."));
			return 1;
		}
		response.append(_localSocket.readAll());
		result = Cli::DecodeReply(response);
	}
	const auto reply = std::get_if<Cli::Reply>(&result);
	if (!reply) {
		LOG(("Cleanup: bad response to the quit command."));
		return 1;
	}
	const auto processId = reply->processId;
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
	} else if (e->type() == QEvent::ApplicationPaletteChange) {
		_applicationPaletteChanges.fire({});
	} else if (e->type() == DeadlockDetector::PingPongEvent::Type()) {
		postEvent(
			static_cast<DeadlockDetector::PingPongEvent*>(e)->sender(),
			new DeadlockDetector::PingPongEvent(this));
	}
	return QApplication::event(e);
}

void Sandbox::socketError() {
	if (Quitting()) {
		return;
	} else if (_forwarding == Forwarding::Connecting) {
		_forwarding = Forwarding::Done;
		const auto &launch = Launcher::Instance().launchRequest();
		if (std::holds_alternative<Cli::Quit>(launch.action)) {
			return Quit();
		}
		return startPrimary();
	}
	finishForwarding(u"Could not deliver the launch request."_q);
}

void Sandbox::finishForwarding(const QString &error) {
	if (Quitting() || _forwarding != Forwarding::WaitingReply) {
		return;
	}
	_forwarding = Forwarding::Done;
	if (!error.isEmpty()) {
		LOG(("Sandbox Error: %1").arg(error));
		_forwardingError = Cli::PrintFailure(error);
	}
	Quit();
}

void Sandbox::sendLaunchRequest() {
	if (Quitting() || _forwarding != Forwarding::Connecting) {
		return;
	}
	_forwarding = Forwarding::WaitingReply;
	if (!Platform::LocalSocketPeerAllowed(_localSocket.socketDescriptor())) {
		return finishForwarding(u"Untrusted local application instance."_q);
	}

	const auto request = Cli::EncodeRequest(
		Launcher::Instance().launchRequest(),
		_activation,
		qgetenv("XDG_ACTIVATION_TOKEN"));
	if (!request) {
		return finishForwarding(u"Too much data for one launch request."_q);
	} else if (request->isEmpty()) {
		return finishForwarding();
	}
	DEBUG_LOG(("Sandbox Info: sending launch request."));
	if (_localSocket.write(*request) != request->size()) {
		return finishForwarding(u"Could not send the launch request."_q);
	}
	base::call_delayed(
		kIpcTimeout,
		this,
		[=] { finishForwarding(u"Running instance did not respond."_q); });
}

void Sandbox::socketWritten(qint64/* bytes*/) {
	if (_localSocket.state() != QLocalSocket::ConnectedState) {
		LOG(("Socket is not connected %1").arg(_localSocket.state()));
		return;
	}
	if (_localSocket.bytesToWrite()) {
		return;
	}
	LOG(("Launch request sent, waiting for a response..."));
}

void Sandbox::socketReading() {
	if (Quitting() || _forwarding != Forwarding::WaitingReply) {
		return;
	}
	_localSocketReadData.append(_localSocket.readAll());
	const auto result = Cli::DecodeReply(_localSocketReadData);
	if (const auto reply = std::get_if<Cli::Reply>(&result)) {
		_forwarding = Forwarding::Done;
		if (reply->windowId) {
			Platform::ActivateOtherProcess(reply->processId, reply->windowId);
		}
		LOG(("Launch response received, processId = %1, windowId = %2")
			.arg(reply->processId)
			.arg(reply->windowId));
		Quit();
	} else if (std::holds_alternative<Cli::Invalid>(result)) {
		finishForwarding(u"Invalid reply from the running instance."_q);
	}
}

void Sandbox::startPrimary() {
	const auto &launch = Launcher::Instance().launchRequest();
	const auto e = _localSocket.error();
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
		client->setReadBufferSize(Cli::kMaxRequestSize + 1);
		_localClients.push_back(LocalClient{ .socket = client });
		connect(
			client,
			&QLocalSocket::readyRead,
			this,
			[=] { readClient(client); });
		connect(
			client,
			&QLocalSocket::disconnected,
			this,
			[=] {
				removeClients();
				client->deleteLater();
			});
		if (client->bytesAvailable()) {
			readClient(client);
		}
	}
}

void Sandbox::readClient(not_null<QLocalSocket*> socket) {
	const auto bytes = socket->readAll();
	const auto i = ranges::find(
		_localClients,
		socket.get(),
		&LocalClient::socket);
	if (i == _localClients.end()) {
		return;
	}
	auto result = i->reader.feed(bytes);
	if (std::holds_alternative<Cli::Invalid>(result)) {
		LOG(("Sandbox Error: invalid launch request."));
		socket->abort();
		return;
	}
	const auto message = std::get_if<Cli::Message>(&result);
	if (!message) {
		return;
	}
	if (!message->token.isEmpty()) {
		qputenv("XDG_ACTIVATION_TOKEN", message->token);
	}

	// Window activation may run a nested event loop and remove this client.
	const auto guard = QPointer<QLocalSocket>(socket.get());
	auto &action = message->action;
	if (const auto control = std::get_if<Cli::Control>(&action)) {
		const auto reply = [=](QByteArray payload) {
			if (guard) {
				guard->write("DATA:" + payload.toBase64() + ';');
			}
		};
		for (const auto &command : control->commands) {
			const auto payload = HandleExternalControl(
				command,
				socket,
				(control->commands.size() == 1)
					? reply
					: Fn<void(QByteArray)>());
			if (!guard || payload.isEmpty()) {
				return;
			}
			reply(payload);
		}
		return;
	}
	auto id = uint64();
	if (const auto activation = std::get_if<Cli::Activation>(&action)) {
		id = applyActivation(std::move(*activation));
	} else {
		Quit();
	}
	if (guard) {
		const auto reply = Cli::EncodeReply({
			.processId = quint64(QApplication::applicationPid()),
			.windowId = id,
		});
		socket->write(reply);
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
#ifndef DESKTOP_APP_DISABLE_PRIVATE_QT_API
	if (e->type() == QEvent::DragEnter) {
		// Qt keeps a bare pointer to a target destroyed without a leave.
		QDragManager::self()->setCurrentTarget(nullptr, true);
	}
#endif // !DESKTOP_APP_DISABLE_PRIVATE_QT_API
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
		qintptr *result) {
	registerEnterFromEventLoop();
	return false;
}

rpl::producer<> Sandbox::widgetUpdateRequests() const {
	return _widgetUpdateRequests.events();
}

rpl::producer<> Sandbox::applicationPaletteChanges() const {
	return _applicationPaletteChanges.events();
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

uint64 Sandbox::applyActivation(Cli::Activation activation) {
	const auto open = !activation.urls.isEmpty();
	// WHY: without Application the passcode state is unknown.
	const auto activate = !open
		|| !IsAppLaunched()
		|| ranges::any_of(activation.urls, [](const QUrl &url) {
			return StartUrlRequiresActivate(url.toString());
		});
	if (activation.settings) {
		_activation.settings = true;
		if (_application) {
			_application->checkStartSettings();
		}
	}
	_activation.urls << std::move(activation.urls);
	const auto activated = (open && _application)
		? _application->checkStartUrlsActivating()
		: QPointer<QWidget>();
	if (!activate) {
		return 0;
	} else if (const auto window = activated.data()) {
		const auto id = Platform::ActivationWindowId(window);
		base::Platform::ActivateThisProcessWindow(window->winId());
		return id;
	} else if (IsAppLaunched() && App().activePrimaryWindow()) {
		const auto window = App().activePrimaryWindow();
		const auto id = Platform::ActivationWindowId(window->widget());
		window->activate();
		return id;
	} else if (const auto window = PreLaunchWindow::instance()) {
		const auto id = Platform::ActivationWindowId(window);
		window->activate();
		return id;
	}
	return 0;
}

} // namespace Core

namespace crl {

rpl::producer<> on_main_update_requests() {
	return Core::Sandbox::Instance().widgetUpdateRequests();
}

} // namespace crl
