/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "platform/win/integration_win.h"

#include "base/platform/win/base_windows_winrt.h"
#include "core/application.h"
#include "core/sandbox.h"
#include "lang/lang_keys.h"
#include "platform/win/windows_app_user_model_id.h"
#include "platform/win/windows_taskbar_buttons.h"
#include "platform/win/tray_win.h"
#include "platform/win/wallet_protection_win.h"
#include "platform/platform_integration.h"
#include "mainwindow.h"
#include "tray.h"
#include "window/window_controller.h"


#include <QtCore/QAbstractNativeEventFilter>
#include <QtCore/QQueue>
#include <QtGui/QGuiApplication>
#include <qpa/qwindowsysteminterface.h>
#include <private/qguiapplication_p.h>

#include <mutex>
#include <propvarutil.h>
#include <propkey.h>
#include <winsock2.h>
#include <ws2ipdef.h>
#include <iphlpapi.h>

namespace Platform {
namespace {

constexpr auto kPowerBroadcastDebounce = crl::time(1000);

HHOOK gVkPacketHook = nullptr;
std::mutex gVkPacketMutex;
QQueue<QChar> gVkPacketQueue;
QChar gVkPacketHighSurrogate;

bool IsCurrentProcessForeground() {
	const auto fg = GetForegroundWindow();
	if (!fg) {
		return false;
	}
	DWORD pid = 0;
	GetWindowThreadProcessId(fg, &pid);
	return (pid == GetCurrentProcessId());
}

LRESULT CALLBACK VkPacketKeyboardHook(int nCode, WPARAM wParam, LPARAM lParam) {
	if (nCode == HC_ACTION
		&& (wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN)) {
		const auto info = reinterpret_cast<const KBDLLHOOKSTRUCT*>(lParam);
		if (info && info->vkCode == VK_PACKET && IsCurrentProcessForeground()) {
			const auto ch = QChar(static_cast<ushort>(info->scanCode));
			if (!ch.isNull()) {
				std::lock_guard<std::mutex> lock(gVkPacketMutex);
				gVkPacketQueue.enqueue(ch);
			}
		}
	}
	return CallNextHookEx(gVkPacketHook, nCode, wParam, lParam);
}

VOID CALLBACK RouteChanged(
		PVOID context,
		PMIB_IPFORWARD_ROW2 row,
		MIB_NOTIFICATION_TYPE type) {
	static_cast<SingleQueuedInvokation*>(context)->call();
}

} // namespace

WindowsIntegration::WindowsIntegration()
: _routeChanges([=] { requestConnectionCheck(); }) {
}

void WindowsIntegration::init() {
	RegisterWalletProtectionProvider();
	NotifyRouteChange2(
		AF_UNSPEC,
		RouteChanged,
		&_routeChanges,
		FALSE,
		&_routeChangesNotification);
	_powerBroadcastTimer.setCallback([=] {
		if (_powerState == PowerState::SuspendNotified) {
			_powerState = PowerState::SuspendSettled;
		} else if (_powerState == PowerState::AutomaticResumeNotified) {
			_powerState = PowerState::AutomaticResumeSettled;
		} else if (_powerState == PowerState::UserResumeNotified) {
			_powerState = PowerState::Awake;
		}
	});
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
	using namespace QNativeInterface::Private;
	const auto native = qApp->nativeInterface<QWindowsApplication>();
	if (native) {
		native->setHasBorderInFullScreenDefault(true);
	}
#endif // Qt >= 6.5.0
	QCoreApplication::instance()->installNativeEventFilter(this);
	if (!gVkPacketHook) {
		gVkPacketHook = SetWindowsHookExW(
			WH_KEYBOARD_LL,
			VkPacketKeyboardHook,
			GetModuleHandleW(nullptr),
			0);
	}
	_taskbarCreatedMsgId = RegisterWindowMessage(L"TaskbarButtonCreated");
}

WindowsIntegration::~WindowsIntegration() {
	if (gVkPacketHook) {
		UnhookWindowsHookEx(gVkPacketHook);
		gVkPacketHook = nullptr;
	}
	if (_routeChangesNotification) {
		CancelMibChangeNotify2(_routeChangesNotification);
	}
}

ITaskbarList3 *WindowsIntegration::taskbarList() const {
	return _taskbarList.get();
}

WindowsIntegration &WindowsIntegration::Instance() {
	return static_cast<WindowsIntegration&>(Integration::Instance());
}

bool WindowsIntegration::nativeEventFilter(
		const QByteArray &eventType,
		void *message,
		native_event_filter_result *result) {
	return Core::Sandbox::Instance().customEnterFromEventLoop([&] {
		const auto msg = static_cast<MSG*>(message);
		return processEvent(
			msg->hwnd,
			msg->message,
			msg->wParam,
			msg->lParam,
			(LRESULT*)result);
	});
}

void WindowsIntegration::createCustomJumpList() {
	_jumpList = base::WinRT::TryCreateInstance<ICustomDestinationList>(
		CLSID_DestinationList);
	if (_jumpList) {
		refreshCustomJumpList();
	}
}

void WindowsIntegration::refreshCustomJumpList() {
	auto added = false;
	auto maxSlots = UINT();
	auto removed = (IObjectArray*)nullptr;
	auto hr = _jumpList->BeginList(&maxSlots, IID_PPV_ARGS(&removed));
	if (!SUCCEEDED(hr)) {
		return;
	}
	const auto guard = gsl::finally([&] {
		if (added) {
			_jumpList->CommitList();
		} else {
			_jumpList->AbortList();
		}
	});

	auto shellLink = base::WinRT::TryCreateInstance<IShellLink>(
		CLSID_ShellLink);
	if (!shellLink) {
		return;
	}

	// Set the path to your application and the command-line argument for quitting
	const auto exe = QDir::toNativeSeparators(cExeDir() + cExeName());
	const auto dir = QDir::toNativeSeparators(QDir(cWorkingDir()).absolutePath());
	const auto icon = Tray::QuitJumpListIconPath();
	shellLink->SetArguments(L"-quit");
	shellLink->SetPath(exe.toStdWString().c_str());
	shellLink->SetWorkingDirectory(dir.toStdWString().c_str());
	shellLink->SetIconLocation(icon.toStdWString().c_str(), 0);

	if (const auto propertyStore = shellLink.try_as<IPropertyStore>()) {
		auto appIdPropVar = PROPVARIANT();
		hr = InitPropVariantFromString(
			AppUserModelId::Id().c_str(),
			&appIdPropVar);
		if (SUCCEEDED(hr)) {
			hr = propertyStore->SetValue(
				AppUserModelId::Key(),
				appIdPropVar);
			PropVariantClear(&appIdPropVar);
		}
		auto titlePropVar = PROPVARIANT();
		hr = InitPropVariantFromString(
			tr::lng_quit_from_tray(tr::now).toStdWString().c_str(),
			&titlePropVar);
		if (SUCCEEDED(hr)) {
			hr = propertyStore->SetValue(PKEY_Title, titlePropVar);
			PropVariantClear(&titlePropVar);
		}
		propertyStore->Commit();
	}

	auto collection = base::WinRT::TryCreateInstance<IObjectCollection>(
		CLSID_EnumerableObjectCollection);
	if (!collection) {
		return;
	}
	collection->AddObject(shellLink.get());

	_jumpList->AddUserTasks(collection.get());
	added = true;
}

void WindowsIntegration::setupTaskbarButtons(HWND window) {
	const auto controller = Core::App().activePrimaryWindow();
	if (!controller
		|| reinterpret_cast<HWND>(controller->widget()->winId()) != window) {
		return;
	}
	if (!_taskbarButtons || _taskbarButtons->window() != window) {
		_taskbarButtons = std::make_unique<TaskbarButtons>(
			_taskbarList.get(),
			window);
	}
	_taskbarButtons->buttonsCreated();
}

bool WindowsIntegration::handleVkPacket(
		HWND hWnd,
		UINT msg,
		WPARAM wParam,
		LPARAM lParam,
		LRESULT *result) {
	if (msg == WM_KEYDOWN
		&& wParam == VK_PACKET
		&& !_synthesizingVkPacketUp) {
		// Synchronously clear any stale VK_PACKET entry from Qt's
		// QWindowsKeyMapper::key_recorder before Qt translates this
		// WM_KEYDOWN and its paired WM_CHAR.
		_synthesizingVkPacketUp = true;
		SendMessage(hWnd, WM_KEYUP, VK_PACKET, lParam | 0xC0000000);
		_synthesizingVkPacketUp = false;
		return false;
	}
	if (msg == WM_CHAR && wParam >= 0x20 && wParam != 0x7f) {
		auto queued = QChar();
		{
			std::lock_guard<std::mutex> lock(gVkPacketMutex);
			if (!gVkPacketQueue.isEmpty()) {
				queued = gVkPacketQueue.dequeue();
			}
		}
		if (!queued.isNull()) {
			if (queued.isHighSurrogate()) {
				gVkPacketHighSurrogate = queued;
				if (result) {
					*result = 0;
				}
				return true;
			}
			auto text = QString();
			if (queued.isLowSurrogate() && !gVkPacketHighSurrogate.isNull()) {
				const QChar pair[2] = { gVkPacketHighSurrogate, queued };
				text = QString(pair, 2);
				gVkPacketHighSurrogate = QChar();
			} else {
				gVkPacketHighSurrogate = QChar();
				if (queued.unicode() < 0x20) {
					return false;
				}
				text = QString(queued);
			}
			if (const auto focusWindow = QGuiApplication::focusWindow()) {
				QWindowSystemInterface::handleKeyEvent(
					focusWindow,
					QEvent::KeyPress,
					0,
					Qt::NoModifier,
					text);
				QWindowSystemInterface::handleKeyEvent(
					focusWindow,
					QEvent::KeyRelease,
					0,
					Qt::NoModifier,
					text);
			}
			if (result) {
				*result = 0;
			}
			return true;
		}
	}
	return false;
}

bool WindowsIntegration::processEvent(
		HWND hWnd,
		UINT msg,
		WPARAM wParam,
		LPARAM lParam,
		LRESULT *result) {
	if (handleVkPacket(hWnd, msg, wParam, lParam, result)) {
		return true;
	}
	if (msg && msg == _taskbarCreatedMsgId) {
		if (!_taskbarList) {
			_taskbarList = base::WinRT::TryCreateInstance<ITaskbarList3>(
				CLSID_TaskbarList,
				CLSCTX_ALL);
			if (_taskbarList) {
				createCustomJumpList();
			}
		}
		if (_taskbarList) {
			setupTaskbarButtons(hWnd);
		}
	}

	// WHY: no WM_ENDSESSION case on purpose. Quitting from this filter destroys
	// the windows while QWindowsContext::windowsProc still uses their
	// QWindowsWindow; Qt's session manager emits aboutToQuit after that use.
	switch (msg) {
	case WM_COMMAND:
		if (HIWORD(wParam) == THBN_CLICKED && _taskbarButtons) {
			_taskbarButtons->buttonClicked(LOWORD(wParam));
		}
		break;

	case WM_TIMECHANGE:
		Core::App().checkAutoLockIn(100);
		break;

	case WM_WTSSESSION_CHANGE:
		if (wParam == WTS_SESSION_LOGOFF
			|| wParam == WTS_SESSION_LOCK) {
			Core::App().setScreenIsLocked(true);
		} else if (wParam == WTS_SESSION_LOGON
			|| wParam == WTS_SESSION_UNLOCK) {
			Core::App().setScreenIsLocked(false);
		}
		break;

	case WM_POWERBROADCAST:
		if (wParam == PBT_APMSUSPEND) {
			if (_powerState != PowerState::SuspendNotified) {
				Core::App().notifySystemSleep();
			}
			_powerState = PowerState::SuspendNotified;
			_powerBroadcastTimer.callOnce(kPowerBroadcastDebounce);
		} else if (wParam == PBT_APMRESUMEAUTOMATIC) {
			if (_powerState == PowerState::Awake
				|| _powerState == PowerState::AutomaticResumeSettled
				|| _powerState == PowerState::UserResumeNotified) {
				Core::App().notifySystemSleep();
			}
			if (_powerState != PowerState::AutomaticResumeNotified) {
				requestConnectionCheck();
			}
			_powerState = PowerState::AutomaticResumeNotified;
			_powerBroadcastTimer.callOnce(kPowerBroadcastDebounce);
		} else if (wParam == PBT_APMRESUMESUSPEND) {
			if (_powerState == PowerState::Awake) {
				Core::App().notifySystemSleep();
			}
			if (_powerState == PowerState::Awake
				|| _powerState == PowerState::SuspendNotified
				|| _powerState == PowerState::SuspendSettled) {
				requestConnectionCheck();
			}
			_powerState = PowerState::UserResumeNotified;
			_powerBroadcastTimer.callOnce(kPowerBroadcastDebounce);
		}
		break;

	case WM_SETTINGCHANGE:
		RefreshTaskbarThemeValue();
#if QT_VERSION < QT_VERSION_CHECK(6, 5, 0)
		Core::App().settings().setSystemDarkMode(Platform::IsDarkMode());
#endif // Qt < 6.5.0
		Core::App().tray().updateIconCounters();
		if (_taskbarButtons) {
			_taskbarButtons->refreshTheme();
		}
		if (_jumpList) {
			refreshCustomJumpList();
		}
		break;
	}
	return false;
}

std::unique_ptr<Integration> CreateIntegration() {
	return std::make_unique<WindowsIntegration>();
}

} // namespace Platform
