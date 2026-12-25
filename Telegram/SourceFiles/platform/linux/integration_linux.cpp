/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "platform/linux/integration_linux.h"

#include "platform/platform_integration.h"
#include "base/platform/base_platform_info.h"
#include "base/platform/linux/base_linux_xdp_utilities.h"
#include "core/sandbox.h"
#include "core/application.h"
#if QT_VERSION < QT_VERSION_CHECK(6, 5, 0)
#include "core/core_settings.h"
#endif
#include "main/main_domain.h"
#include "base/random.h"
#include "base/qt_connection.h"

#include <QtCore/QAbstractEventDispatcher>

#include <gio/gio.hpp>
#include <logind/logind.hpp>
#include <xdpinhibit/xdpinhibit.hpp>

#ifdef __GLIBC__
#include <malloc.h>
#endif // __GLIBC__

namespace Platform {
namespace {

using namespace gi::repository;
namespace GObject = gi::repository::GObject;

class Application : public Gio::impl::ApplicationImpl {
public:
	Application();

	void before_emit_(GLib::Variant platformData) noexcept override {
		if (Platform::IsWayland()) {
			static const auto keys = {
				"activation-token",
				"desktop-startup-id",
			};
			for (const auto &key : keys) {
				if (auto token = platformData.lookup_value(key)) {
					qputenv(
						"XDG_ACTIVATION_TOKEN",
						token.get_string(nullptr).c_str());
					break;
				}
			}
		}
	}

	void activate_() noexcept override {
		Core::Sandbox::Instance().customEnterFromEventLoop([] {
			Core::App().activate();
		});
	}

	void open_(
			gi::Collection<gi::DSpan, ::GFile*, gi::transfer_none_t> files,
			const gi::cstring_v hint) noexcept override {
		for (auto file : files) {
			QFileOpenEvent e(QUrl(QString::fromStdString(file.get_uri())));
			QGuiApplication::sendEvent(qApp, &e);
		}
	}

	void add_platform_data_(
			GLib::VariantBuilder_Ref builder) noexcept override {
		if (Platform::IsWayland()) {
			const auto token = qgetenv("XDG_ACTIVATION_TOKEN");
			if (!token.isEmpty()) {
				builder.add_value(
					GLib::Variant::new_dict_entry(
						GLib::Variant::new_string("activation-token"),
						GLib::Variant::new_variant(
							GLib::Variant::new_string(token.toStdString()))));
				qunsetenv("XDG_ACTIVATION_TOKEN");
			}
		}
	}
};

Application::Application()
: Gio::impl::ApplicationImpl(this) {
	const auto appId = QGuiApplication::desktopFileName().toStdString();
	if (Gio::Application::id_is_valid(appId)) {
		set_application_id(appId);
	}
	set_flags(Gio::ApplicationFlags::HANDLES_OPEN_);

	auto actionMap = Gio::ActionMap(*this);

	auto quitAction = Gio::SimpleAction::new_("quit");
	quitAction.signal_activate().connect([](
			Gio::SimpleAction,
			GLib::Variant parameter) {
		Core::Sandbox::Instance().customEnterFromEventLoop([] {
			Core::Quit();
		});
	});
	actionMap.add_action(quitAction);
}

gi::ref_ptr<Application> MakeApplication() {
	const auto result = gi::make_ref<Application>();
	if (const auto registered = result->register_(); !registered) {
		LOG(("App Error: Failed to register: %1").arg(
			registered.error().message_().c_str()));
		return nullptr;
	}
	return result;
}

class LinuxIntegration final : public Integration, public base::has_weak_ptr {
public:
	LinuxIntegration();

	void init() override;

private:
	[[nodiscard]] XdpInhibit::Inhibit inhibit() {
		return _inhibitProxy;
	}

	void initSystemSleep();
	void initInhibit();

	const gi::ref_ptr<Application> _application;
	XdpInhibit::InhibitProxy _inhibitProxy;
	Logind::ManagerProxy _logindProxy;
#if QT_VERSION < QT_VERSION_CHECK(6, 5, 0)
	base::Platform::XDP::SettingWatcher _darkModeWatcher;
#endif // Qt < 6.5.0
#ifdef __GLIBC__
	base::qt_connection _memoryTrim;
	crl::time _memoryTrimmed = 0;
#endif // __GLIBC__
	rpl::lifetime _lifetime;

};

LinuxIntegration::LinuxIntegration()
: _application(MakeApplication())
#if QT_VERSION < QT_VERSION_CHECK(6, 5, 0)
, _darkModeWatcher(
	"org.freedesktop.appearance",
	"color-scheme",
	[](GLib::Variant value) {
		Core::Sandbox::Instance().customEnterFromEventLoop([&] {
			Core::App().settings().setSystemDarkMode(value.get_uint32() == 1);
		});
})
#endif // Qt < 6.5.0
{
	LOG(("Icon theme: %1").arg(QIcon::themeName()));
	LOG(("Fallback icon theme: %1").arg(QIcon::fallbackThemeName()));

	if (!QCoreApplication::eventDispatcher()->inherits(
		"QEventDispatcherGlib")) {
		g_warning("Qt is running without GLib event loop integration, "
			"expect various functionality to not to work.");
	}

#ifdef __GLIBC__
	_memoryTrim = QObject::connect(
		QCoreApplication::eventDispatcher(),
		&QAbstractEventDispatcher::aboutToBlock,
		[=] {
			if (crl::now() - _memoryTrimmed >= 10000) {
				malloc_trim(0);
				_memoryTrimmed = crl::now();
			}
		});
#endif // __GLIBC__
}

void LinuxIntegration::init() {
	initSystemSleep();

	Core::App().domain().activeChanges(
	) | rpl::take(1) | rpl::on_next([=] {
		const auto weak = base::make_weak(this);
		auto monitor = Gio::NetworkMonitor::get_default();
		const auto id = monitor.signal_network_changed().connect([=](
				Gio::NetworkMonitor,
				gboolean) {
			crl::on_main(weak, [=] {
				requestConnectionCheck();
			});
		});
		_lifetime.add([=]() mutable {
			monitor.disconnect(id);
		});
	}, _lifetime);

	XdpInhibit::InhibitProxy::new_for_bus(
		Gio::BusType::SESSION_,
		Gio::DBusProxyFlags::NONE_,
		base::Platform::XDP::kService,
		base::Platform::XDP::kObjectPath,
		crl::guard(this, [=](GObject::Object, Gio::AsyncResult res) {
			_inhibitProxy = XdpInhibit::InhibitProxy::new_for_bus_finish(
				res,
				nullptr);

			initInhibit();
		}));
}

void LinuxIntegration::initSystemSleep() {
	const auto info = Logind::Manager::interface_info();
	const auto annotations = gi::wrap_to<gi::Collection<
		gi::ZTSpan,
		GDBusAnnotationInfo*,
		gi::transfer_none_t>>(
			info.gobj_()->annotations,
			gi::transfer_none);
	const auto service = Gio::DBusAnnotationInfo::lookup(
		annotations,
		"org.telegram.DBus.Service");
	const auto objectPath = Gio::DBusAnnotationInfo::lookup(
		annotations,
		"org.telegram.DBus.ObjectPath");
	if (!service || !objectPath) {
		return;
	}

	Logind::ManagerProxy::new_for_bus(
		Gio::BusType::SYSTEM_,
		Gio::DBusProxyFlags::DO_NOT_AUTO_START_
			| Gio::DBusProxyFlags::DO_NOT_LOAD_PROPERTIES_,
		service,
		objectPath,
		crl::guard(this, [=](GObject::Object, Gio::AsyncResult res) {
			_logindProxy = Logind::ManagerProxy::new_for_bus_finish(
				res,
				nullptr);
			if (!_logindProxy) {
				return;
			}
			Logind::Manager(_logindProxy).signal_prepare_for_sleep().connect(
				crl::guard(this, [=](Logind::Manager, gboolean start) {
					Core::App().notifySystemSleep();
					if (!start) {
						requestConnectionCheck();
					}
				}));
		}));
}

void LinuxIntegration::initInhibit() {
	if (!_inhibitProxy) {
		return;
	}

	std::string uniqueName = _inhibitProxy.get_connection().get_unique_name();
	uniqueName.erase(0, 1);
	uniqueName.replace(uniqueName.find('.'), 1, 1, '_');

	const auto handleToken = "tdesktop"
		+ std::to_string(base::RandomValue<uint>());

	const auto sessionHandleToken = "tdesktop"
		+ std::to_string(base::RandomValue<uint>());

	const auto sessionHandle = base::Platform::XDP::kObjectPath
		+ std::string("/session/")
		+ uniqueName
		+ '/'
		+ sessionHandleToken;

	inhibit().signal_state_changed().connect([
		mySessionHandle = sessionHandle
	](
			XdpInhibit::Inhibit,
			const std::string &sessionHandle,
			GLib::Variant state) {
		if (sessionHandle != mySessionHandle) {
			return;
		}

		Core::App().setScreenIsLocked(
			GLib::VariantDict::new_(
				state
			).lookup_value(
				"screensaver-active"
			).get_boolean()
		);
	});

	inhibit().call_create_monitor(
		"",
		GLib::Variant::new_array({
			GLib::Variant::new_dict_entry(
				GLib::Variant::new_string("handle_token"),
				GLib::Variant::new_variant(
					GLib::Variant::new_string(handleToken))),
			GLib::Variant::new_dict_entry(
				GLib::Variant::new_string("session_handle_token"),
				GLib::Variant::new_variant(
					GLib::Variant::new_string(sessionHandleToken))),
		}),
		nullptr);
}

} // namespace

std::unique_ptr<Integration> CreateIntegration() {
	return std::make_unique<LinuxIntegration>();
}

} // namespace Platform
