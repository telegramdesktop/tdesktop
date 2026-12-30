/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "core/cli/cli_ipc.h"
#include "mtproto/mtproto_proxy_data.h"

#include <QtCore/QAbstractNativeEventFilter>
#include <QtNetwork/QLocalServer>
#include <QtNetwork/QLocalSocket>
#include <QtWidgets/QApplication>

class QLockFile;

namespace Test {

// Defined in test/test_popup_hold.cpp, so core includes no test/ header.
[[nodiscard]] bool KeepPopupsOnDeactivate();

} // namespace Test

namespace Core {

extern const char kOptionDeadlockDetector[];

class UpdateChecker;
class Application;

class Sandbox final
	: public QApplication
	, private QAbstractNativeEventFilter {
private:
	auto createEventNestingLevel() {
		incrementEventNestingLevel();
		return gsl::finally([=] { decrementEventNestingLevel(); });
	}

public:
	Sandbox(int &argc, char **argv);

	Sandbox(const Sandbox &other) = delete;
	Sandbox &operator=(const Sandbox &other) = delete;

	int start(Cli::Activation activation);

	void refreshGlobalProxy();

	void postponeCall(FnMut<void()> &&callable);

	// Test-agent-only seam: runs every pending postponed call, and any
	// calls they queue, regardless of loop-nesting tags. No-op without
	// the -testagent switch. Call only from a top-level event context.
	void drainPostponedCalls();

	// Test-agent-only seam: while set, postponed calls queue but never
	// run at event unwinds. The harness brackets synthetic dispatch with
	// it and then drains explicitly. No-op without the -testagent switch.
	void setPostponedCallsDeferred(bool deferred);

	bool notify(QObject *receiver, QEvent *e) override;

	template <typename Callable>
	auto customEnterFromEventLoop(Callable &&callable) {
		registerEnterFromEventLoop();
		const auto wrap = createEventNestingLevel();
		return callable();
	}

	rpl::producer<> widgetUpdateRequests() const;
	rpl::producer<> applicationPaletteChanges() const;

	MTP::ProxyData sandboxProxy() const;

	static Sandbox &Instance() {
		Expects(QCoreApplication::instance() != nullptr);

		return *static_cast<Sandbox*>(QCoreApplication::instance());
	}
	static void QuitWhenStarted();

	~Sandbox();

protected:
	bool event(QEvent *e) override;

private:
	struct LocalClient {
		QLocalSocket *socket = nullptr;
		Cli::RequestReader reader;
	};
	typedef QList<LocalClient> LocalClients;

	struct PostponedCall {
		int loopNestingLevel = 0;
		FnMut<void()> callable;
	};

	void closeApplication(); // will be done in aboutToQuit()
	void checkForQuit(); // will be done in exec()
	void checkForEmptyLoopNestingLevel();
	void registerEnterFromEventLoop();
	void incrementEventNestingLevel();
	void decrementEventNestingLevel();
	bool nativeEventFilter(
		const QByteArray &eventType,
		void *message,
		qintptr *result) override;
	void processPostponedCalls(int level);
	void singleInstanceChecked();
	void launchApplication();
	void setupScreenScale();

	// Return window id for activation.
	uint64 applyActivation(Cli::Activation activation);

	// Single instance application
	enum class Forwarding { Connecting, WaitingReply, Done };
	void socketError();
	void finishForwarding(const QString &error = {});
	void sendLaunchRequest();
	void startPrimary();
	void socketWritten(qint64 bytes);
	void socketReading();
	void newInstanceConnected();
	int stopRunningInstance();

	void readClient(not_null<QLocalSocket*> socket);
	void removeClients();

	QEventLoopLocker _eventLoopLocker;
	const Qt::HANDLE _mainThreadId = nullptr;
	int _eventNestingLevel = 0;
	int _loopNestingLevel = 0;
	std::vector<int> _previousLoopNestingLevels;
	std::vector<PostponedCall> _postponedCalls;
	bool _postponedCallsDeferred = false;

	Cli::Activation _activation;
	std::unique_ptr<Application> _application;

	QString _localServerName;
	QByteArray _localSocketReadData;
	QLocalServer _localServer;
	QLocalSocket _localSocket;
	LocalClients _localClients;
	std::unique_ptr<QLockFile> _lockFile;
	int _forwardingError = 0;
	Forwarding _forwarding = Forwarding::Connecting;
	bool _started = false;
	static bool QuitOnStartRequested;

	std::unique_ptr<UpdateChecker> _updateChecker;

	QByteArray _lastCrashDump;
	MTP::ProxyData _sandboxProxy;

	rpl::event_stream<> _widgetUpdateRequests;
	rpl::event_stream<> _applicationPaletteChanges;

	std::unique_ptr<QThread> _deadlockDetector;

	rpl::lifetime _lifetime;

};

} // namespace Core
