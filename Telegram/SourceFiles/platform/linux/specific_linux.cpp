/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "platform/linux/specific_linux.h"

#include "base/openssl_help.h"
#include "base/random.h"
#include "base/platform/base_platform_info.h"
#include "base/platform/linux/base_linux_dbus_utilities.h"
#include "base/platform/linux/base_linux_xcb_utilities.h"
#include "base/platform/linux/base_linux_xdp_utilities.h"
#include "base/platform/linux/base_linux_app_launch_context.h"
#include "base/platform/base_platform_process.h"
#include "lang/lang_keys.h"
#include "core/launcher.h"
#include "core/sandbox.h"
#include "core/application.h"
#include "core/update_checker.h"
#include "core/version.h"
#include "data/data_location.h"
#include "platform/linux/widget_helper_linux.h"
#include "window/window_controller.h"
#include "webview/platform/linux/webview_linux_webkitgtk.h"

#include <QtWidgets/QApplication>
#include <QtWidgets/QSystemTrayIcon>
#include <QtGui/QDesktopServices>
#include <QtCore/QStandardPaths>
#include <QtCore/QProcess>

#include <kshell.h>
#include <ksandbox.h>

#include <xdgdbus/xdgdbus.hpp>
#include <xdpbackground/xdpbackground.hpp>
#include <xdpopenuri/xdpopenuri.hpp>
#include <xdprequest/xdprequest.hpp>

#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <cstdlib>
#include <unistd.h>
#include <dirent.h>
#include <pwd.h>

namespace {

using namespace gi::repository;
namespace GObject = gi::repository::GObject;
using namespace Platform;

void PortalAutostart(bool enabled, Fn<void(bool)> done) {
	const auto executable = ExecutablePathForShortcuts();
	if (executable.isEmpty()) {
		if (done) {
			done(false);
		}
		return;
	}

	XdpBackground::BackgroundProxy::new_for_bus(
		Gio::BusType::SESSION_,
		Gio::DBusProxyFlags::NONE_,
		base::Platform::XDP::kService,
		base::Platform::XDP::kObjectPath,
		[=](GObject::Object, Gio::AsyncResult res) {
			auto proxy = XdpBackground::BackgroundProxy::new_for_bus_finish(
				res);

			if (!proxy) {
				if (done) {
					Gio::DBusErrorNS_::strip_remote_error(proxy.error());
					LOG(("Portal Autostart Error: %1").arg(
						proxy.error().message_().c_str()));
					done(false);
				}
				return;
			}

			auto interface = XdpBackground::Background(*proxy);

			const auto handleToken = "tdesktop"
				+ std::to_string(base::RandomValue<uint>());

			auto uniqueName = std::string(
				proxy->get_connection().get_unique_name());
			uniqueName.erase(0, 1);
			uniqueName.replace(uniqueName.find('.'), 1, 1, '_');

			const auto parent = []() -> QPointer<QWidget> {
				const auto active = Core::App().activeWindow();
				if (!active) {
					return nullptr;
				}

				return active->widget().get();
			}();

			const auto window = std::make_shared<base::unique_qptr<QWidget>>(
				std::in_place,
				parent);

			auto &raw = **window;
			raw.setAttribute(Qt::WA_DontShowOnScreen);
			raw.setWindowFlag(Qt::Window);
			raw.setWindowModality(Qt::WindowModal);
			raw.show();

			XdpRequest::RequestProxy::new_(
				proxy->get_connection(),
				Gio::DBusProxyFlags::NONE_,
				base::Platform::XDP::kService,
				base::Platform::XDP::kObjectPath
					+ std::string("/request/")
					+ uniqueName
					+ '/'
					+ handleToken,
				nullptr,
				[=](GObject::Object, Gio::AsyncResult res) mutable {
					auto requestProxy = XdpRequest::RequestProxy::new_finish(
						res);

					if (!requestProxy) {
						if (done) {
							Gio::DBusErrorNS_::strip_remote_error(
								requestProxy.error());
							LOG(("Portal Autostart Error: %1").arg(
								requestProxy.error().message_().c_str()));
							done(false);
						}
						return;
					}

					auto request = XdpRequest::Request(*requestProxy);
					const auto signalId = std::make_shared<ulong>();
					*signalId = request.signal_response().connect([=](
							XdpRequest::Request,
							guint response,
							GLib::Variant) mutable {
						auto &sandbox = Core::Sandbox::Instance();
						sandbox.customEnterFromEventLoop([&] {
							(void)window; // don't destroy until finish

							if (response) {
								if (done) {
									LOG(("Portal Autostart Error: "
										"Request denied"));
									done(false);
								}
							} else if (done) {
								done(enabled);
							}

							request.disconnect(*signalId);
						});
					});

					std::vector<std::string> commandline;
					commandline.push_back(executable.toStdString());
					if (Core::Launcher::Instance().customWorkingDir()) {
						commandline.push_back("-workdir");
						commandline.push_back(cWorkingDir().toStdString());
					}
					commandline.push_back("-autostart");

					const auto finish = [=](
							GObject::Object,
							Gio::AsyncResult res) mutable {
						auto &sandbox = Core::Sandbox::Instance();
						sandbox.customEnterFromEventLoop([&] {
							const auto result =
								interface.call_request_background_finish(res);

							if (!result) {
								if (done) {
									const auto &error = result.error();
									Gio::DBusErrorNS_::strip_remote_error(
										error);
									LOG(("Portal Autostart Error: %1").arg(
										error.message_().c_str()));
									done(false);
								}

								request.disconnect(*signalId);
							}
						});
					};

					const auto parentWindow = parent
						? parent->windowHandle()
						: nullptr;

					base::Platform::XDP::ParentWindowID(parentWindow, [=](
							std::string parentWindowId) mutable {
						interface.call_request_background(
							parentWindowId,
							GLib::Variant::new_array({
								GLib::Variant::new_dict_entry(
									GLib::Variant::new_string("handle_token"),
									GLib::Variant::new_variant(
										GLib::Variant::new_string(
											handleToken))),
								GLib::Variant::new_dict_entry(
									GLib::Variant::new_string("reason"),
									GLib::Variant::new_variant(
										GLib::Variant::new_string(
											tr::lng_settings_auto_start(
												tr::now).toStdString()))),
								GLib::Variant::new_dict_entry(
									GLib::Variant::new_string("autostart"),
									GLib::Variant::new_variant(
										GLib::Variant::new_boolean(enabled))),
								GLib::Variant::new_dict_entry(
									GLib::Variant::new_string("commandline"),
									GLib::Variant::new_variant(
										GLib::Variant::new_strv(
											commandline))),
								GLib::Variant::new_dict_entry(
									GLib::Variant::new_string(
										"dbus-activatable"),
									GLib::Variant::new_variant(
										GLib::Variant::new_boolean(false))),
							}),
							finish);
					});
				});
		});
}

bool GenerateDesktopFile(
		const QString &targetPath,
		const QStringList &args = {},
		bool onlyMainGroup = false,
		bool silent = false) {
	const auto executable = ExecutablePathForShortcuts();
	if (targetPath.isEmpty() || executable.isEmpty()) {
		return false;
	}

	DEBUG_LOG(("App Info: placing .desktop file to %1").arg(targetPath));
	if (!QDir(targetPath).exists()) QDir().mkpath(targetPath);

	const auto sourceFile = u":/misc/org.telegram.desktop.desktop"_q;
	const auto targetFile = targetPath
		+ QGuiApplication::desktopFileName()
		+ u".desktop"_q;

	const auto sourceText = [&] {
		QFile source(sourceFile);
		if (source.open(QIODevice::ReadOnly)) {
			return source.readAll().toStdString();
		}
		return std::string();
	}();

	if (sourceText.empty()) {
		if (!silent) {
			LOG(("App Error: Could not open '%1' for read").arg(sourceFile));
		}
		return false;
	}

	auto target = GLib::KeyFile::new_();
	const auto loaded = target.load_from_data(
		sourceText,
		-1,
		GLib::KeyFileFlags::KEEP_COMMENTS_
			| GLib::KeyFileFlags::KEEP_TRANSLATIONS_);

	if (!loaded) {
		if (!silent) {
			LOG(("App Error: %1").arg(loaded.error().message_().c_str()));
		}
		return false;
	}

	for (const auto &group : target.get_groups(nullptr)) {
		if (onlyMainGroup && group != "Desktop Entry") {
			const auto removed = target.remove_group(group);
			if (!removed) {
				if (!silent) {
					LOG(("App Error: %1").arg(
						removed.error().message_().c_str()));
				}
				return false;
			}
			continue;
		}

		if (target.has_key(group, "TryExec", nullptr)) {
			target.set_string(
				group,
				"TryExec",
				KShell::joinArgs({ executable }).replace(
					'\\',
					qstr("\\\\")).toStdString());
		}

		if (target.has_key(group, "Exec", nullptr)) {
			if (group == "Desktop Entry" && !args.isEmpty()) {
				QStringList exec;
				exec.append(executable);
				if (Core::Launcher::Instance().customWorkingDir()) {
					exec.append(u"-workdir"_q);
					exec.append(cWorkingDir());
				}
				exec.append(args);
				target.set_string(
					group,
					"Exec",
					KShell::joinArgs(exec).replace(
						'\\',
						qstr("\\\\")).toStdString());
			} else {
				auto exec = KShell::splitArgs(
					QString::fromStdString(
						target.get_string(group, "Exec", nullptr)
					).replace(
						qstr("\\\\"),
						qstr("\\")));

				if (!exec.isEmpty()) {
					exec[0] = executable;
					if (Core::Launcher::Instance().customWorkingDir()) {
						exec.insert(1, u"-workdir"_q);
						exec.insert(2, cWorkingDir());
					}
					target.set_string(
						group,
						"Exec",
						KShell::joinArgs(exec).replace(
							'\\',
							qstr("\\\\")).toStdString());
				}
			}
		}
	}

	if (!args.isEmpty()) {
		target.remove_key("Desktop Entry", "DBusActivatable");
	}

	const auto saved = target.save_to_file(targetFile.toStdString());
	if (!saved) {
		if (!silent) {
			LOG(("App Error: %1").arg(saved.error().message_().c_str()));
		}
		return false;
	}

	QFile::setPermissions(
		targetFile,
		QFile::permissions(targetFile)
			| QFileDevice::ExeOwner
			| QFileDevice::ExeGroup
			| QFileDevice::ExeOther);

	if (!Core::UpdaterDisabled()) {
		DEBUG_LOG(("App Info: removing old .desktop files"));
		QFile::remove(u"%1telegram.desktop"_q.arg(targetPath));
		QFile::remove(u"%1telegramdesktop.desktop"_q.arg(targetPath));

		const auto appimagePath = u"file://%1%2"_q.arg(
			cExeDir(),
			cExeName()).toUtf8();

		char md5Hash[33] = { 0 };
		hashMd5Hex(
			appimagePath.constData(),
			appimagePath.size(),
			md5Hash);

		QFile::remove(u"%1appimagekit_%2-%3.desktop"_q.arg(
			targetPath,
			md5Hash,
			AppName.utf16().replace(' ', '_')));

		const auto d = QFile::encodeName(QDir(cWorkingDir()).absolutePath());
		hashMd5Hex(d.constData(), d.size(), md5Hash);

		if (!Core::Launcher::Instance().customWorkingDir()) {
			QFile::remove(u"%1org.telegram.desktop._%2.desktop"_q.arg(
				targetPath,
				md5Hash));

			const auto exePath = QFile::encodeName(
				cExeDir() + cExeName());
			hashMd5Hex(exePath.constData(), exePath.size(), md5Hash);
		}

		QFile::remove(u"%1org.telegram.desktop.%2.desktop"_q.arg(
			targetPath,
			md5Hash));
	}

	return true;
}

bool GenerateServiceFile(bool silent = false) {
	const auto executable = ExecutablePathForShortcuts();
	if (executable.isEmpty()) {
		return false;
	}

	const auto targetPath = QStandardPaths::writableLocation(
		QStandardPaths::GenericDataLocation) + u"/dbus-1/services/"_q;

	const auto targetFile = targetPath
		+ QGuiApplication::desktopFileName()
		+ u".service"_q;

	DEBUG_LOG(("App Info: placing D-Bus service file to %1").arg(targetPath));
	if (!QDir(targetPath).exists()) QDir().mkpath(targetPath);

	auto target = GLib::KeyFile::new_();
	constexpr auto group = "D-BUS Service";

	target.set_string(
		group,
		"Name",
		QGuiApplication::desktopFileName().toStdString());

	QStringList exec;
	exec.append(executable);
	if (Core::Launcher::Instance().customWorkingDir()) {
		exec.append(u"-workdir"_q);
		exec.append(cWorkingDir());
	}
	target.set_string(
		group,
		"Exec",
		KShell::joinArgs(exec).toStdString());

	const auto saved = target.save_to_file(targetFile.toStdString());
	if (!saved) {
		if (!silent) {
			LOG(("App Error: %1").arg(saved.error().message_().c_str()));
		}
		return false;
	}

	if (!Core::UpdaterDisabled()
			&& !Core::Launcher::Instance().customWorkingDir()) {
		DEBUG_LOG(("App Info: removing old D-Bus service files"));

		char md5Hash[33] = { 0 };
		const auto d = QFile::encodeName(QDir(cWorkingDir()).absolutePath());
		hashMd5Hex(d.constData(), d.size(), md5Hash);

		QFile::remove(u"%1org.telegram.desktop._%2.service"_q.arg(
			targetPath,
			md5Hash));
	}

	XdgDBus::DBusProxy::new_for_bus(
		Gio::BusType::SESSION_,
		Gio::DBusProxyFlags::NONE_,
		base::Platform::DBus::kService,
		base::Platform::DBus::kObjectPath,
		[=](GObject::Object, Gio::AsyncResult res) {
			auto interface = XdgDBus::DBus(
				XdgDBus::DBusProxy::new_for_bus_finish(res, nullptr));

			if (!interface) {
				return;
			}

			interface.call_reload_config(nullptr);
		});

	return true;
}

void InstallLauncher() {
	static const auto DisabledByEnv = !qEnvironmentVariableIsEmpty(
		"DESKTOPINTEGRATION");

	// don't update desktop file for alpha version or if updater is disabled
	if (cAlphaVersion()
			|| Core::UpdaterDisabled()
			|| KSandbox::isInside()
			|| DisabledByEnv) {
		return;
	}

	const auto applicationsPath = QStandardPaths::writableLocation(
		QStandardPaths::ApplicationsLocation) + '/';

	GenerateDesktopFile(applicationsPath);
	GenerateServiceFile();

	const auto icons = QStandardPaths::writableLocation(
		QStandardPaths::GenericDataLocation) + u"/icons/"_q;

	const auto appIcons = icons + u"/hicolor/256x256/apps/"_q;
	if (!QDir(appIcons).exists()) QDir().mkpath(appIcons);

	const auto icon = appIcons + ApplicationIconName() + u".png"_q;
	QFile::remove(icon);
	QFile::remove(icons + u"telegram.png"_q);
	if (QFile::copy(u":/gui/art/logo_256.png"_q, icon)) {
		DEBUG_LOG(("App Info: Icon copied to '%1'").arg(icon));
	}

	const auto symbolicIcons = icons + u"/hicolor/symbolic/apps/"_q;
	if (!QDir().exists(symbolicIcons)) QDir().mkpath(symbolicIcons);

	const auto monochromeIcons = {
		QString(),
		u"attention"_q,
		u"mute"_q,
	};

	for (const auto &icon : monochromeIcons) {
		const auto target = symbolicIcons
			+ ApplicationIconName()
			+ (!icon.isEmpty() ? u"-"_q + icon : QString())
			+ u"-symbolic.svg"_q;
		QFile::remove(target);
		QFile::copy(
			u":/gui/icons/tray/monochrome%1.svg"_q.arg(
				!icon.isEmpty() ? u"_"_q + icon : QString()),
			target);
	}

	QProcess::execute("update-desktop-database", {
		applicationsPath
	});
}

[[nodiscard]] QByteArray HashForSocketPath() {
	constexpr auto kHashForSocketPathLength = 24;

	const auto binary = openssl::Sha256(
		bytes::make_span(Core::Launcher::Instance().instanceHash()));
	const auto base64 = QByteArray(
		reinterpret_cast<const char*>(binary.data()),
		binary.size()).toBase64(QByteArray::Base64UrlEncoding);
	return base64.mid(0, kHashForSocketPathLength);
}

void AppInfoCheckScheme(
		const std::string &scheme,
		Fn<void(Gio::AppInfo, Fn<void()>)> callback,
		Fn<void()> fail) {
	// TODO: use get_default_for_uri_scheme_async once we can use GLib 2.74
	if (auto appInfo = Gio::AppInfo::get_default_for_uri_scheme(scheme)) {
		callback(appInfo, fail);
		return;
	}
	fail();
}

void PortalCheckScheme(
		const std::string &scheme,
		Fn<void(Fn<void()>)> callback,
		Fn<void()> fail) {
	XdpOpenURI::OpenURIProxy::new_for_bus(
		Gio::BusType::SESSION_,
		Gio::DBusProxyFlags::NONE_,
		base::Platform::XDP::kService,
		base::Platform::XDP::kObjectPath,
		[=](GObject::Object, Gio::AsyncResult res) {
			auto interface = XdpOpenURI::OpenURI(
				XdpOpenURI::OpenURIProxy::new_for_bus_finish(res, nullptr));

			if (!interface) {
				fail();
				return;
			}

			interface.call_scheme_supported(
				scheme,
				GLib::Variant::new_array(
					GLib::VariantType::new_("{sv}"),
					{}),
				[=](GObject::Object, Gio::AsyncResult res) mutable {
					const auto result
						= interface.call_scheme_supported_finish(res);

					if (!result || !std::get<1>(*result)) {
						fail();
						return;
					}

					callback(fail);
				});
		});
}

[[nodiscard]] QByteArray ReadCpuFile(const QString &path) {
	auto file = QFile(path);
	return file.open(QIODevice::ReadOnly)
		? file.readAll().trimmed()
		: QByteArray();
}

} // namespace

namespace Platform {

void SetApplicationIcon(const QIcon &icon) {
	QApplication::setWindowIcon(icon);
}

QString SingleInstanceLocalServerName(const QString &hash) {
#if defined Q_OS_LINUX && QT_VERSION >= QT_VERSION_CHECK(6, 2, 0)
	if (KSandbox::isSnap()) {
		return u"snap."_q
			+ qEnvironmentVariable("SNAP_INSTANCE_NAME")
			+ '.'
			+ hash;
	}
	return hash + '-' + QCoreApplication::applicationName();
#else // Q_OS_LINUX && Qt >= 6.2.0
	return QDir::tempPath()
		+ '/'
		+ hash
		+ '-'
		+ QCoreApplication::applicationName();
#endif // !Q_OS_LINUX || Qt < 6.2.0
}

// WHY: abstract sockets have no file permissions, and another user can
// bind a predictable socket path first, so both endpoints must verify
// their peer before exchanging single-instance records.
bool LocalSocketPeerAllowed(qintptr descriptor) {
#ifdef Q_OS_LINUX
	auto credentials = ucred();
	auto size = socklen_t(sizeof(credentials));
	return (descriptor >= 0)
		&& !getsockopt(
			int(descriptor),
			SOL_SOCKET,
			SO_PEERCRED,
			&credentials,
			&size)
		&& (size == sizeof(credentials))
		&& (credentials.uid == geteuid());
#else // Q_OS_LINUX
	auto uid = uid_t();
	auto gid = gid_t();
	return (descriptor >= 0)
		&& !getpeereid(int(descriptor), &uid, &gid)
		&& (uid == geteuid());
#endif // !Q_OS_LINUX
}

#if QT_VERSION < QT_VERSION_CHECK(6, 5, 0)
std::optional<bool> IsDarkMode() {
	auto result = base::Platform::XDP::ReadSetting(
		"org.freedesktop.appearance",
		"color-scheme");

	return result.has_value()
		? std::make_optional(result->get_uint32() == 1)
		: std::nullopt;
}
#endif // Qt < 6.5.0

bool AutostartSupported() {
	return true;
}

void AutostartToggle(bool enabled, Fn<void(bool)> done) {
	if (KSandbox::isFlatpak()) {
		PortalAutostart(enabled, done);
		return;
	}

	const auto success = [&] {
		const auto autostart = QStandardPaths::writableLocation(
			QStandardPaths::GenericConfigLocation)
			+ u"/autostart/"_q;

		if (!enabled) {
			return QFile::remove(
				autostart
					+ QGuiApplication::desktopFileName()
					+ u".desktop"_q);
		}

		return GenerateDesktopFile(
			autostart,
			{ u"-autostart"_q },
			true,
			!done);
	}();

	if (done) {
		done(enabled && success);
	}
}

bool AutostartSkip() {
	return !cAutoStart();
}

bool TrayIconSupported() {
	return QSystemTrayIcon::isSystemTrayAvailable();
}

bool SkipTaskbarSupported() {
	if (IsX11()) {
		return base::Platform::XCB::IsSupportedByWM(
			base::Platform::XCB::Connection(),
			"_NET_WM_STATE_SKIP_TASKBAR");
	}

	return false;
}

QString ExecutablePathForShortcuts() {
	if (Core::UpdaterDisabled()) {
		const auto &arguments = Core::Launcher::Instance().arguments();
		if (!arguments.isEmpty()) {
			const auto result = QFileInfo(arguments.first()).fileName();
			if (!result.isEmpty()) {
				return result;
			}
		}
		return cExeName();
	}
	return cExeDir() + cExeName();
}

} // namespace Platform

QString psAppDataPath() {
	// Previously we used ~/.TelegramDesktop, so look there first.
	// If we find data there, we should still use it.
	auto home = QDir::homePath();
	if (!home.isEmpty()) {
		auto oldPath = home + u"/.TelegramDesktop/"_q;
		auto oldSettingsBase = oldPath + u"tdata/settings"_q;
		if (QFile::exists(oldSettingsBase + '0')
			|| QFile::exists(oldSettingsBase + '1')
			|| QFile::exists(oldSettingsBase + 's')) {
			return oldPath;
		}
	}

	return QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + '/';
}

void psDoCleanup() {
	try {
		Platform::AutostartToggle(false);
		psSendToMenu(false, true);
	} catch (...) {
	}
}

int psCleanup() {
	psDoCleanup();
	return 0;
}

void psDoFixPrevious() {
}

int psFixPrevious() {
	psDoFixPrevious();
	return 0;
}

namespace Platform {

void start() {
	WidgetHelper::Hold();

	QGuiApplication::setDesktopFileName([&] {
		if (KSandbox::isFlatpak()) {
			return qEnvironmentVariable("FLATPAK_ID");
		}

		if (KSandbox::isSnap()) {
			return qEnvironmentVariable("SNAP_INSTANCE_NAME")
				+ '_'
				+ cExeName();
		}

		if (!Core::UpdaterDisabled()) {
			return u"org.telegram.desktop._%1"_q.arg(
				Core::Launcher::Instance().instanceHash().constData());
		}

		return u"org.telegram.desktop"_q;
	}());

	LOG(("App ID: %1").arg(QGuiApplication::desktopFileName()));

	if (!qEnvironmentVariableIsSet("XDG_ACTIVATION_TOKEN")
		&& qEnvironmentVariableIsSet("DESKTOP_STARTUP_ID")) {
		qputenv("XDG_ACTIVATION_TOKEN", qgetenv("DESKTOP_STARTUP_ID"));
	}

	qputenv("PULSE_PROP_application.name", AppName.utf8());
	qputenv(
		"PULSE_PROP_application.icon_name",
		ApplicationIconName().toUtf8());

	GLib::set_prgname(cExeName().toStdString());
	GLib::set_application_name(AppName.data());

	Webview::WebKitGTK::SetSocketPath(u"%1/%2-%3-webview-{}"_q.arg(
		QDir::tempPath(),
		HashForSocketPath(),
		u"TD"_q).toStdString());

	InstallLauncher();
}

void finish() {
}

PermissionStatus GetPermissionStatus(PermissionType type) {
	return PermissionStatus::Granted;
}

void RequestPermission(PermissionType type, Fn<void(PermissionStatus)> resultCallback) {
	resultCallback(PermissionStatus::Granted);
}

void OpenSystemSettingsForPermission(PermissionType type) {
}

bool OpenSystemSettings(SystemSettingsType type) {
	if (type == SystemSettingsType::Audio) {
		struct Command {
			QString command;
			QStringList arguments;
		};
		auto options = std::vector<Command>();
		const auto add = [&](const char *option, const char *arg = nullptr) {
			auto command = Command{ .command = option };
			if (arg) {
				command.arguments.push_back(arg);
			}
			options.push_back(std::move(command));
		};
		add("unity-control-center", "sound");
		add("kcmshell6", "kcm_pulseaudio");
		add("kcmshell5", "kcm_pulseaudio");
		add("kcmshell4", "phonon");
		add("gnome-control-center", "sound");
		add("cinnamon-settings", "sound");
		add("mate-volume-control");
		add("pavucontrol-qt");
		add("pavucontrol");
		add("alsamixergui");
		return ranges::any_of(options, [](const Command &command) {
			QProcess process;
			if (KSandbox::isInside()) {
				process.setProgram("which");
				process.setArguments({command.command});
				KSandbox::startHostProcess(process);
				process.waitForFinished();
				if (process.exitStatus() != QProcess::NormalExit
						|| process.exitCode() != 0) {
					return false;
				}
			}
			process.setProgram(command.command);
			process.setArguments(command.arguments);
			const auto hostContext = KSandbox::makeHostContext(process);
			process.setProgram(hostContext.program);
			process.setArguments(hostContext.arguments);
			return process.startDetached();
		});
	}
	return true;
}

void NewVersionLaunched(int oldVersion) {
	if (oldVersion <= 5014003 && cAutoStart()) {
		AutostartToggle(true);
	}
}

QImage DefaultApplicationIcon() {
	return Window::Logo();
}

void ActivateThisProcess() {
	const auto window = Core::IsAppLaunched()
		? Core::App().activeWindow()
		: nullptr;
	if (window) {
		base::Platform::ActivateThisProcessWindow(
			window->widget()->winId());
	}
}

QString ApplicationIconName() {
	static const auto Result = KSandbox::isSnap()
		? u"snap.%1."_q.arg(qEnvironmentVariable("SNAP_INSTANCE_NAME"))
		: QGuiApplication::desktopFileName().remove(
		u"._"_q + Core::Launcher::Instance().instanceHash());
	return Result;
}

QString LocalizedCurrencyName(
		const QString &currency,
		const QString &languageId) {
	return QString();
}

CoreCounts CountCores() {
	struct Speed {
		int64 capacity = 0;
		int64 frequency = 0;
	};
	const auto root = u"/sys/devices/system/cpu/"_q;
	const auto cpus = QDir(root).entryList(
		{ u"cpu[0-9]*"_q },
		QDir::Dirs | QDir::NoDotAndDotDot);
	auto cores = base::flat_map<QByteArray, Speed>();
	for (const auto &cpu : cpus) {
		const auto path = root + cpu + u'/';
		if (ReadCpuFile(path + u"online"_q) == "0") {
			continue;
		}
		auto core = ReadCpuFile(path + u"topology/core_cpus_list"_q);
		if (core.isEmpty()) {
			core = ReadCpuFile(path + u"topology/thread_siblings_list"_q);
		}
		if (core.isEmpty()) {
			return {};
		}
		auto &known = cores[core];
		known.capacity = std::max(
			known.capacity,
			ReadCpuFile(path + u"cpu_capacity"_q).toLongLong());
		known.frequency = std::max(
			known.frequency,
			ReadCpuFile(path + u"cpufreq/cpuinfo_max_freq"_q).toLongLong());
	}
	const auto count = [&](int64 Speed::*field) {
		auto fastest = int64();
		for (const auto &[core, speed] : cores) {
			if (speed.*field <= 0) {
				return 0;
			}
			fastest = std::max(fastest, speed.*field);
		}
		return int(ranges::count_if(cores, [&](const auto &entry) {
			return (entry.second.*field * 10 >= fastest * 9);
		}));
	};
	const auto capacity = count(&Speed::capacity);
	return {
		.physical = int(cores.size()),
		.performance = capacity ? capacity : count(&Speed::frequency),
	};
}

std::vector<QString> KeyboardLanguages() {
	return {};
}

void LaunchMaps(const Data::LocationPoint &point, Fn<void()> fail) {
	const auto url = QUrl(
		u"geo:%1,%2"_q.arg(point.latAsString(), point.lonAsString()));

	AppInfoCheckScheme(url.scheme().toStdString(), [=](
			Gio::AppInfo appInfo,
			Fn<void()> fail) {
		// TODO: use launch_uris_async once we can use GLib 2.60
		if (!appInfo.launch_uris(
				{ url.toString().toStdString() },
				base::Platform::AppLaunchContext(),
				nullptr)) {
			fail();
		}
	}, [=] {
		PortalCheckScheme(url.scheme().toStdString(), [=](Fn<void()> fail) {
			if (!QDesktopServices::openUrl(url)) {
				fail();
			}
		}, fail);
	});
}

namespace ThirdParty {

void start() {
}

} // namespace ThirdParty

} // namespace Platform

void psSendToMenu(bool send, bool silent) {
}

bool linuxMoveFile(const char *from, const char *to) {
	auto ffrom = std::unique_ptr<FILE, int(*)(FILE*)>(
		fopen(from, "rb"),
		fclose);
	if (!ffrom) {
		return false;
	}
	auto fto = std::unique_ptr<FILE, int(*)(FILE*)>(
		fopen(to, "wb"),
		fclose);
	if (!fto) {
		return false;
	}
	static const int BufSize = 65536;
	char buf[BufSize];
	while (const auto size = fread(buf, 1, BufSize, ffrom.get())) {
		if (fwrite(buf, 1, size, fto.get()) != size) {
			return false;
		}
	}
	if (ferror(ffrom.get())
		|| ferror(fto.get())
		|| fflush(fto.get()) != 0) {
		return false;
	}

	struct stat fst = {}; // from http://stackoverflow.com/questions/5486774/keeping-fileowner-and-permissions-after-copying-file-in-c
	if (fstat(fileno(ffrom.get()), &fst) != 0) {
		return false;
	}
	//update to the same uid/gid
	if (fchown(fileno(fto.get()), fst.st_uid, fst.st_gid) != 0) {
		return false;
	}
	//update the permissions
	if (fchmod(fileno(fto.get()), fst.st_mode) != 0) {
		return false;
	}

	const auto fromClosed = (fclose(ffrom.release()) == 0);
	const auto toClosed = (fclose(fto.release()) == 0);
	if (!fromClosed || !toClosed) {
		return false;
	}

	if (unlink(from)) {
		return false;
	}

	return true;
}
