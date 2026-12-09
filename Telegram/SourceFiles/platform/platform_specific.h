/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

namespace Core {
enum class QuitReason;
} // namespace Core

namespace Data {
class LocationPoint;
} // namespace Data

namespace Platform {

void start();
void finish();

// Passed to the instance relaunched from its original location after an
// App Translocation fix, so a relaunch that is still translocated stops
// instead of trying again.
inline constexpr auto kUntranslocatedArgument = "-untranslocated";

// Returns false when startup must stop right away: the process was
// started by macOS from a read-only translocated copy of the bundle and
// either relaunched itself from the original location or told the user.
[[nodiscard]] bool CheckAppTranslocation();

enum class PermissionStatus {
	Granted,
	CanRequest,
	Denied,
};

enum class PermissionType {
	Microphone,
	Camera,
};

enum class SystemSettingsType {
	Audio,
};

void SetApplicationIcon(const QIcon &icon);
[[nodiscard]] QString SingleInstanceLocalServerName(const QString &hash);
[[nodiscard]] bool LocalSocketPeerAllowed(qintptr descriptor);
[[nodiscard]] PermissionStatus GetPermissionStatus(PermissionType type);
void RequestPermission(PermissionType type, Fn<void(PermissionStatus)> resultCallback);
void OpenSystemSettingsForPermission(PermissionType type);
bool OpenSystemSettings(SystemSettingsType type);
void IgnoreApplicationActivationRightNow();
void SetMemoryPressureCallback(Fn<void()> callback);
// macOS Hide (Cmd+H) leaves Qt windows shown and unminimized.
[[nodiscard]] rpl::producer<bool> ApplicationHiddenValue();
[[nodiscard]] int64 ClipboardChangeCount();
[[nodiscard]] bool AutostartSupported();
void AutostartRequestStateFromSystem(Fn<void(bool)> callback);
void AutostartToggle(bool enabled, Fn<void(bool)> done = nullptr);
[[nodiscard]] bool AutostartSkip();
[[nodiscard]] bool TrayIconSupported();
[[nodiscard]] bool SkipTaskbarSupported();
[[nodiscard]] bool ScreenshotProtectionSupported();
[[nodiscard]] bool AmbientScreenshotProtectionSupported();
void SetWindowScreenshotProtection(not_null<QWidget*> window, bool enabled);
void WriteCrashDumpDetails();
void NewVersionLaunched(int oldVersion);
[[nodiscard]] QImage DefaultApplicationIcon();
[[nodiscard]] QString ApplicationIconName();
[[nodiscard]] bool PreventsQuit(Core::QuitReason reason);
[[nodiscard]] QString ExecutablePathForShortcuts();
void LaunchMaps(const Data::LocationPoint &point, Fn<void()> fail);
[[nodiscard]] QString LocalizedCurrencyName(
	const QString &currency,
	const QString &languageId);
struct CoreCounts {
	int physical = 0;
	int performance = 0;
};
[[nodiscard]] CoreCounts CountCores();
[[nodiscard]] std::vector<QString> KeyboardLanguages();

#if QT_VERSION < QT_VERSION_CHECK(6, 5, 0)
[[nodiscard]] std::optional<bool> IsDarkMode();
#endif // Qt < 6.5.0

namespace ThirdParty {

void start();
void finish();

} // namespace ThirdParty
} // namespace Platform

#ifdef Q_OS_WIN
#include "platform/win/specific_win.h"
#elif defined Q_OS_MACOS // Q_OS_WIN
#include "platform/mac/specific_mac.h"
#else // Q_OS_WIN || Q_OS_MACOS
#include "platform/linux/specific_linux.h"
#endif // else for Q_OS_WIN || Q_OS_MACOS
