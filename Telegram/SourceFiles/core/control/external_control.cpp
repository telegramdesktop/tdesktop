/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "core/control/external_control.h"

#include "base/random.h"
#include "base/timer.h"
#include "boxes/connection_box.h"
#include "boxes/stacked_box_actions.h"
#include "core/control/folders_control.h"
#include "core/application.h"
#include "core/core_settings.h"
#include "core/update_checker.h"
#include "main/main_account.h"
#include "main/main_domain.h"
#include "mtproto/facade.h"
#include "mtproto/proxy_check.h"
#include "storage/localstorage.h"
#include "storage/storage_domain.h"
#include "ui/layers/generic_box.h"
#include "ui/text/text_utilities.h"
#include "ui/toast/toast.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/labels.h"
#include "ui/qt_object_factory.h"
#include "ui/vertical_list.h"
#include "window/themes/window_theme.h"
#include "window/notifications_manager.h"
#include "window/window_controller.h"

#include "styles/style_boxes.h"
#include "styles/style_layers.h"
#include "styles/style_widgets.h"

#include <QtCore/QFileInfo>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtWidgets/QApplication>
#include <QtWidgets/QWidget>

namespace Core {

bool HasThemeExtension(const QString &path) {
	return path.endsWith(u".tdesktop-theme"_q, Qt::CaseInsensitive)
		|| path.endsWith(u".tdesktop-palette"_q, Qt::CaseInsensitive);
}

namespace {

constexpr auto kParallelChecks = 4;
constexpr auto kProbeTimeout = crl::time(5000);
constexpr auto kWebProbeTimeout = crl::time(12000);
constexpr auto kAutomationKey = std::string_view("automation.enabled");
constexpr auto kUndoDuration = crl::time(8000);

struct WindowEntry {
	not_null<Window::Controller*> controller;
	QWidget *window = nullptr;
};

[[nodiscard]] bool AutomationEnabled() {
	return Core::App().settings().readPref<bool>(kAutomationKey, false);
}

void FillAutomationConfirmBox(
		not_null<Ui::GenericBox*> box,
		const QString &text,
		Fn<void()> enable) {
	box->setTitle(rpl::single(u"Local automation"_q));
	box->addRow(object_ptr<Ui::FlatLabel>(
		box,
		rpl::single(text),
		st::boxLabel));

	const auto cancel = [=] {
		box->closeBox();
	};
	struct Entry {
		QString text;
		Fn<void()> callback;
	};
	auto entries = std::vector<Entry>{
		{ u"Enable"_q, enable },
		{ u"Cancel"_q, cancel },
		{ u"Not sure"_q, cancel },
	};
	for (auto i = int(entries.size()) - 1; i > 0; --i) {
		std::swap(entries[i], entries[base::RandomIndex(i + 1)]);
	}

	const auto content = box->verticalLayout();
	Ui::AddSkip(content);
	auto actions = Ui::StackedBoxActions(box, st::localAutomationBox);
	for (const auto &entry : entries) {
		const auto button = actions.add(rpl::single(entry.text));
		button->setClickedCallback(entry.callback);
	}
}

void RequestEnableAutomation() {
	const auto window = Core::App().activePrimaryWindow();
	if (!window) {
		return;
	}
	static QPointer<Ui::GenericBox> current;
	if (current) {
		return;
	}
	const auto show = window->uiShow();

	const auto second = [=](not_null<Ui::GenericBox*> box) {
		current = box.get();
		FillAutomationConfirmBox(
			box,
			u"Just to be sure — confirm once more to enable local "
			u"automation."_q,
			[=] {
				if (!Core::App().passcodeLocked()) {
					Core::App().settings().writePref<bool>(
						kAutomationKey,
						true);
				}
				box->closeBox();
			});
	};
	const auto first = [=](not_null<Ui::GenericBox*> box) {
		current = box.get();
		FillAutomationConfirmBox(
			box,
			u"An external program is trying to control "
			u"Telegram Desktop over the local socket — read open "
			u"windows and activate them, change the proxy and theme, "
			u"turn notifications on or off, lock the app, read chat IDs "
			u"and edit synced chat folders.\n\n"
			u"Enable local automation? While it is on, anything running "
			u"under your user account can control the app."_q,
			[=] {
				box->closeBox();
				if (!Core::App().passcodeLocked()) {
					show->showBox(Box(second));
				}
			});
	};
	show->show(Box(first));
}

[[nodiscard]] QByteArray Pack(QJsonObject object) {
	return QJsonDocument(object).toJson(QJsonDocument::Compact);
}

[[nodiscard]] QByteArray Error(const QString &text) {
	auto object = QJsonObject();
	object.insert(u"ok"_q, false);
	object.insert(u"error"_q, text);
	return Pack(object);
}

[[nodiscard]] std::vector<WindowEntry> CollectWindows() {
	auto result = std::vector<WindowEntry>();
	for (const auto widget : QApplication::topLevelWidgets()) {
		const auto controller = App().findWindow(widget);
		if (!controller) {
			continue;
		}
		auto already = false;
		for (const auto &entry : result) {
			if (entry.controller.get() == controller) {
				already = true;
				break;
			}
		}
		if (!already) {
			result.push_back({ controller, widget->window() });
		}
	}
	ranges::sort(result, [](const WindowEntry &a, const WindowEntry &b) {
		if (a.controller->isPrimary() != b.controller->isPrimary()) {
			return a.controller->isPrimary();
		}
		return a.controller.get() < b.controller.get();
	});
	return result;
}

[[nodiscard]] QByteArray HandleWindows() {
	const auto active = App().activeWindow();
	auto list = QJsonArray();
	auto index = 0;
	for (const auto &entry : CollectWindows()) {
		auto object = QJsonObject();
		object.insert(u"id"_q, index++);
		object.insert(u"title"_q, entry.window->windowTitle());
		object.insert(u"primary"_q, entry.controller->isPrimary());
		object.insert(u"active"_q, (entry.controller.get() == active));
		list.append(object);
	}
	auto object = QJsonObject();
	object.insert(u"ok"_q, true);
	object.insert(u"windows"_q, list);
	return Pack(object);
}

[[nodiscard]] QByteArray HandleActivate(int index) {
	const auto windows = CollectWindows();
	if (index < 0 || index >= int(windows.size())) {
		return Error(u"no such window"_q);
	}
	windows[index].controller->activate();
	auto object = QJsonObject();
	object.insert(u"ok"_q, true);
	object.insert(u"activated"_q, index);
	return Pack(object);
}

[[nodiscard]] QByteArray HandleCycle() {
	const auto windows = CollectWindows();
	if (windows.empty()) {
		return Error(u"no windows"_q);
	}
	const auto active = App().activeWindow();
	auto current = 0;
	for (auto i = 0, count = int(windows.size()); i != count; ++i) {
		if (windows[i].controller.get() == active) {
			current = i;
			break;
		}
	}
	const auto next = (current + 1) % int(windows.size());
	windows[next].controller->activate();
	auto object = QJsonObject();
	object.insert(u"ok"_q, true);
	object.insert(u"activated"_q, next);
	return Pack(object);
}

[[nodiscard]] QByteArray HandleLock() {
	// Match the shortcut's verified lock availability.
	if (!App().domain().local().hasLocalPasscode()) {
		return Error(u"no local passcode set"_q);
	}
	const auto already = App().passcodeLocked();
	if (!already) {
		App().lockByPasscode();
	}
	auto object = QJsonObject();
	object.insert(u"ok"_q, true);
	object.insert(u"locked"_q, true);
	object.insert(u"changed"_q, !already);
	return Pack(object);
}

[[nodiscard]] QString ProxyTypeName(MTP::ProxyData::Type type) {
	switch (type) {
	case MTP::ProxyData::Type::Socks5: return u"socks5"_q;
	case MTP::ProxyData::Type::Http: return u"http"_q;
	case MTP::ProxyData::Type::Mtproto: return u"mtproto"_q;
	case MTP::ProxyData::Type::Web: return u"web"_q;
	case MTP::ProxyData::Type::None: break;
	}
	return u"none"_q;
}

[[nodiscard]] QString ProxyModeName(MTP::ProxyData::Settings settings) {
	switch (settings) {
	case MTP::ProxyData::Settings::Enabled: return u"enabled"_q;
	case MTP::ProxyData::Settings::Disabled: return u"disabled"_q;
	case MTP::ProxyData::Settings::System: break;
	}
	return u"system"_q;
}

[[nodiscard]] QString ProxyAddress(const MTP::ProxyData &proxy) {
	return (proxy.type == MTP::ProxyData::Type::Web)
		? proxy.webAddress()
		: proxy.host;
}

[[nodiscard]] QString ProxyLabel(const MTP::ProxyData &proxy) {
	return ProxyTypeName(proxy.type)
		+ u" "_q
		+ ProxyAddress(proxy)
		+ u":"_q
		+ QString::number(proxy.port);
}

void ShowUndoToast(const QString &text, Fn<void()> undo) {
	const auto window = App().activePrimaryWindow();
	if (!window) {
		return;
	}
	auto content = TextWithEntities{ text + u" "_q };
	content.append(Ui::Text::Link(u"Undo"_q));
	const auto instance
		= std::make_shared<base::weak_ptr<Ui::Toast::Instance>>();
	*instance = window->uiShow()->showToast({
		.text = std::move(content),
		.filter = [=](const auto &...) {
			undo();
			if (const auto strong = instance->get()) {
				strong->hideAnimated();
			}
			return false;
		},
		.duration = kUndoDuration,
	});
}

[[nodiscard]] int ProxyIndexByArgument(const QString &argument) {
	const auto &proxies = App().settings().proxy();
	auto ok = false;
	const auto index = argument.toInt(&ok);
	if (ok) {
		return (index >= 0 && index < int(proxies.list().size()))
			? index
			: -1;
	}
	const auto proxy = ProxiesBoxController::ProxyFromLink(argument);
	return proxy ? proxies.indexInList(proxy) : -1;
}

using CheckState = MTP::ProxyCheckResult::State;

[[nodiscard]] QJsonValue Availability(CheckState state) {
	return (state == CheckState::NotTested)
		? QJsonValue(QJsonValue::Null)
		: QJsonValue(state == CheckState::Available);
}

[[nodiscard]] QJsonObject ProxyRow(
		int index,
		const MTP::ProxyData &proxy,
		const MTP::ProxyCheckResult *check = nullptr) {
	auto object = QJsonObject();
	object.insert(u"id"_q, index);
	object.insert(u"type"_q, ProxyTypeName(proxy.type));
	object.insert(u"host"_q, ProxyAddress(proxy));
	object.insert(u"port"_q, int(proxy.port));
	const auto selected = (proxy == App().settings().proxy().selected());
	object.insert(u"selected"_q, selected);
	if (check) {
		object.insert(u"available"_q, Availability(check->state));
		if (check->state == CheckState::Available) {
			object.insert(u"ping_ms"_q, check->ping);
		}
	}
	return object;
}

[[nodiscard]] QByteArray ProxyCheckResponse(
		std::optional<int> index,
		const std::vector<MTP::ProxyData> &proxies,
		const std::vector<MTP::ProxyCheckResult> &results) {
	if (results.empty() || !IsAppLaunched() || !AutomationEnabled()) {
		return Error(u"proxy check cancelled"_q);
	}
	const auto &list = App().settings().proxy().list();
	const auto changed = index
		? (*index >= int(list.size()) || list[*index] != proxies.front())
		: (list != proxies);
	if (changed) {
		return Error(u"proxy list changed"_q);
	}
	auto result = QJsonObject();
	if (index) {
		result = ProxyRow(*index, proxies.front(), &results.front());
	} else {
		auto rows = QJsonArray();
		auto state = CheckState::Available;
		for (auto i = 0; i != int(results.size()); ++i) {
			rows.append(ProxyRow(i, proxies[i], &results[i]));
			if (results[i].state == CheckState::Unavailable
				|| state == CheckState::Available) {
				state = results[i].state;
			}
		}
		result.insert(u"available"_q, Availability(state));
		result.insert(u"proxies"_q, rows);
	}
	result.insert(u"ok"_q, true);
	return Pack(result);
}

class ProxyChecks final : public QObject {
public:
	ProxyChecks(
		not_null<QObject*> context,
		std::optional<int> index,
		Fn<void(QByteArray)> reply);

private:
	void startNext(rpl::lifetime &slot);
	void finish();

	const std::optional<int> _index;
	Fn<void(QByteArray)> _reply;
	const not_null<MTP::Instance*> _mtp = &App().domain().active().mtp();
	const bool _tryIPv6 = App().settings().proxy().tryIPv6();
	std::vector<MTP::ProxyData> _proxies;
	std::vector<MTP::ProxyCheckResult> _results;
	std::array<rpl::lifetime, kParallelChecks> _active;
	base::Timer _deadline{ [=] { finish(); } };
	int _next = 0;
	int _finished = 0;

};

ProxyChecks::ProxyChecks(
	not_null<QObject*> context,
	std::optional<int> index,
	Fn<void(QByteArray)> reply)
: QObject(context)
, _index(index)
, _reply(std::move(reply)) {
	const auto &list = App().settings().proxy().list();
	_proxies = index ? std::vector{ list[*index] } : list;
	_results.resize(_proxies.size());
	connect(
		_mtp,
		&QObject::destroyed,
		this,
		[=] {
			_results.clear();
			finish();
		});
	_deadline.callOnce(kProxyCheckDeadline);
	for (auto &slot : _active) {
		startNext(slot);
	}
}

void ProxyChecks::startNext(rpl::lifetime &slot) {
	if (_next == int(_proxies.size())) {
		return;
	}
	const auto index = _next++;
	slot = MTP::StartProxyCheck(
		_mtp,
		_proxies[index],
		_tryIPv6,
		[=, &slot](MTP::ProxyCheckResult result) {
			_results[index] = result;
			if (++_finished == int(_results.size())) {
				finish();
			} else {
				startNext(slot);
			}
		},
		(_proxies[index].type == MTP::ProxyData::Type::Web)
			? kWebProbeTimeout
			: kProbeTimeout);
}

void ProxyChecks::finish() {
	if (auto reply = base::take(_reply)) {
		for (auto &slot : _active) {
			slot.destroy();
		}
		deleteLater();
		reply(ProxyCheckResponse(_index, _proxies, _results));
	}
}

[[nodiscard]] QByteArray HandleProxyCheck(
		const QString &argument,
		not_null<QObject*> context,
		Fn<void(QByteArray)> reply) {
	static auto running = QPointer<ProxyChecks>();
	if (!reply) {
		return Error(u"send proxy checks separately"_q);
	} else if (running) {
		return Error(u"proxy check already running"_q);
	} else if (!App().domain().started()) {
		return Error(u"account is not ready"_q);
	}
	const auto &proxies = App().settings().proxy();
	auto index = std::optional<int>();
	if (proxies.list().empty()) {
		return Error(u"no proxies configured"_q);
	} else if (argument.isEmpty()) {
		index = proxies.indexInList(proxies.selected());
		if (*index < 0) {
			return Error(u"no proxy selected"_q);
		}
	} else if (argument != u"all"_q) {
		const auto id = argument.toInt();
		if (id < 0
			|| id >= int(proxies.list().size())
			|| QString::number(id) != argument) {
			return Error(u"no such proxy"_q);
		}
		index = id;
	}
	running = Ui::CreateChild<ProxyChecks>(context, index, std::move(reply));
	return {};
}

[[nodiscard]] QByteArray HandleNotifications(std::optional<bool> enabled) {
	if (App().passcodeLocked()) {
		return Error(u"application is locked"_q);
	}
	const auto &settings = App().settings();
	const auto changed = enabled
		&& App().notifications().setEnabled(*enabled);
	auto object = QJsonObject();
	object.insert(u"ok"_q, true);
	object.insert(u"enabled"_q, settings.desktopNotify());
	object.insert(u"sound"_q, settings.soundNotify());
	object.insert(u"flash"_q, settings.flashBounceNotify());
	object.insert(u"changed"_q, changed);
	return Pack(object);
}

[[nodiscard]] QByteArray HandleUpdateCheck(
		not_null<QObject*> context,
		Fn<void(QByteArray)> reply) {
	using Phase = UpdateChecker::Phase;
	if (!reply) {
		return Error(u"send update checks separately"_q);
	} else if (App().passcodeLocked()) {
		return Error(u"application is locked"_q);
	} else if (UpdaterDisabled()) {
		return Error(u"disabled"_q);
	}
	auto checker = UpdateChecker();
	if (!checker.checkNow(UpdateChecker::Origin::External)) {
		return Error(u"disabled"_q);
	}
	const auto lifetime = Ui::CreateChild<rpl::lifetime>(context.get());
	checker.statusValue(
	) | rpl::filter([](const UpdateChecker::Status &status) {
		return status.phase != Phase::Checking;
	}) | rpl::take(1) | rpl::on_next([=](const auto &status) {
		const auto phase = status.phase;
		const auto state = (phase == Phase::Ready)
			? u"ready"_q
			: (phase == Phase::Latest)
			? u"up-to-date"_q
			: (phase == Phase::Loading || phase == Phase::Unpacking)
			? u"downloading"_q
			: QString();
		reply(state.isEmpty()
			? Error(u"failed"_q)
			: Pack({ { u"ok"_q, true }, { u"state"_q, state } }));
	}, *lifetime);
	return {};
}

[[nodiscard]] QByteArray HandleProxyStatus() {
	if (!App().domain().started()) {
		return Error(u"account is not ready"_q);
	}
	const auto state = App().domain().active().mtp().dcstate();
	const auto connected = (state == MTP::ConnectedState);
	const auto &proxies = App().settings().proxy();
	const auto name = connected
		? u"connected"_q
		: (state == MTP::ConnectingState)
		? u"connecting"_q
		: (state < 0)
		? u"waiting"_q
		: u"disconnected"_q;
	auto result = QJsonObject();
	result.insert(u"ok"_q, true);
	result.insert(u"connected"_q, connected);
	result.insert(u"state"_q, name);
	result.insert(u"mode"_q, ProxyModeName(proxies.settings()));
	return Pack(result);
}

[[nodiscard]] QByteArray HandleProxyList() {
	const auto &proxies = App().settings().proxy();
	auto list = QJsonArray();
	for (auto i = 0; i != int(proxies.list().size()); ++i) {
		list.append(ProxyRow(i, proxies.list()[i]));
	}
	auto object = QJsonObject();
	object.insert(u"ok"_q, true);
	object.insert(u"mode"_q, ProxyModeName(proxies.settings()));
	object.insert(u"enabled"_q, proxies.isEnabled());
	object.insert(u"proxies"_q, list);
	return Pack(object);
}

[[nodiscard]] QByteArray HandleProxyAdd(const QString &link) {
	const auto proxy = ProxiesBoxController::ProxyFromLink(link);
	if (proxy.type == MTP::ProxyData::Type::None) {
		return Error(u"invalid proxy link"_q);
	} else if (!proxy) {
		const auto status = proxy.status();
		return Error((status == MTP::ProxyData::Status::Unsupported)
			? u"unsupported proxy"_q
			: (status == MTP::ProxyData::Status::IncorrectSecret)
			? u"incorrect proxy secret"_q
			: u"invalid proxy"_q);
	}
	auto &proxies = App().settings().proxy();
	auto object = QJsonObject();
	object.insert(u"ok"_q, true);
	const auto already = proxies.indexInList(proxy);
	if (already >= 0) {
		object.insert(u"id"_q, already);
		object.insert(u"added"_q, false);
		return Pack(object);
	}
	proxies.addToList(proxy);
	Local::writeSettings();
	ShowUndoToast(u"Proxy added: "_q + ProxyLabel(proxy), [=] {
		auto &current = App().settings().proxy();
		const auto selected = (current.selected() == proxy);
		if (current.removeFromList(proxy) && selected) {
			App().setCurrentProxy(
				MTP::ProxyData(),
				MTP::ProxyData::Settings::System);
		}
		Local::writeSettings();
	});
	object.insert(u"id"_q, proxies.indexInList(proxy));
	object.insert(u"added"_q, true);
	return Pack(object);
}

[[nodiscard]] QByteArray HandleProxyRemove(const QString &argument) {
	const auto index = ProxyIndexByArgument(argument);
	if (index < 0) {
		return Error(u"no such proxy"_q);
	}
	auto &proxies = App().settings().proxy();
	const auto proxy = proxies.list()[index];
	const auto wasSelected = (proxies.selected() == proxy);
	const auto wasSettings = proxies.settings();
	if (!proxies.removeFromList(proxy)) {
		return Error(u"no such proxy"_q);
	}
	if (wasSelected) {
		if (wasSettings == MTP::ProxyData::Settings::Enabled) {
			App().setCurrentProxy(
				MTP::ProxyData(),
				MTP::ProxyData::Settings::System);
		} else {
			proxies.setSelected(MTP::ProxyData());
		}
	}
	Local::writeSettings();
	ShowUndoToast(u"Proxy removed: "_q + ProxyLabel(proxy), [=] {
		auto &current = App().settings().proxy();
		if (current.indexInList(proxy) < 0) {
			current.insertToList(index, proxy);
		}
		if (wasSelected) {
			App().setCurrentProxy(proxy, wasSettings);
		}
		Local::writeSettings();
	});
	auto object = QJsonObject();
	object.insert(u"ok"_q, true);
	object.insert(u"removed"_q, index);
	return Pack(object);
}

[[nodiscard]] QByteArray HandleProxySelect(MTP::ProxyData proxy) {
	auto &proxies = App().settings().proxy();
	const auto wasSelected = proxies.selected();
	const auto wasSettings = proxies.settings();
	App().setCurrentProxy(proxy, MTP::ProxyData::Settings::Enabled);
	Local::writeSettings();
	ShowUndoToast(u"Proxy enabled: "_q + ProxyLabel(proxy), [=] {
		App().setCurrentProxy(wasSelected, wasSettings);
		Local::writeSettings();
	});
	auto object = QJsonObject();
	object.insert(u"ok"_q, true);
	object.insert(u"selected"_q, proxies.indexInList(proxy));
	return Pack(object);
}

[[nodiscard]] QByteArray HandleProxyUse(const QString &argument) {
	const auto index = ProxyIndexByArgument(argument);
	if (index < 0) {
		return Error(u"no such proxy"_q);
	}
	return HandleProxySelect(App().settings().proxy().list()[index]);
}

[[nodiscard]] QByteArray HandleProxyNext() {
	const auto &proxies = App().settings().proxy();
	const auto count = int(proxies.list().size());
	if (!count) {
		return Error(u"no proxies configured"_q);
	}
	const auto current = proxies.indexInList(proxies.selected());
	return HandleProxySelect(proxies.list()[(current + 1) % count]);
}

[[nodiscard]] QByteArray HandleProxyMode(MTP::ProxyData::Settings mode) {
	using Settings = MTP::ProxyData::Settings;
	auto &proxies = App().settings().proxy();
	const auto wasSelected = proxies.selected();
	const auto wasSettings = proxies.settings();
	if (wasSettings == mode) {
		auto result = QJsonObject();
		result.insert(u"ok"_q, true);
		result.insert(u"enabled"_q, proxies.isEnabled());
		return Pack(result);
	} else if (mode == Settings::Enabled) {
		if (!wasSelected && proxies.list().empty()) {
			return Error(u"no proxies configured"_q);
		}
		return HandleProxySelect(wasSelected
			? wasSelected
			: proxies.list().back());
	}
	App().setCurrentProxy(wasSelected, mode);
	Local::writeSettings();
	const auto text = (mode == Settings::System)
		? u"Using system proxy settings."_q
		: u"Proxy disabled."_q;
	ShowUndoToast(text, [=] {
		App().setCurrentProxy(wasSelected, wasSettings);
		Local::writeSettings();
	});
	auto object = QJsonObject();
	object.insert(u"ok"_q, true);
	object.insert(u"enabled"_q, false);
	return Pack(object);
}

[[nodiscard]] QString ThemeName(const Window::Theme::Object &object) {
	if (object.cloud.id) {
		return object.cloud.title.isEmpty()
			? u"cloud theme"_q
			: object.cloud.title;
	} else if (object.pathAbsolute.isEmpty()) {
		return u"default"_q;
	}
	return QFileInfo(object.pathAbsolute).fileName();
}

[[nodiscard]] bool ThemeRestorable(const Window::Theme::Object &object) {
	return Window::Theme::IsEmbeddedTheme(object.pathAbsolute)
		|| (!object.cloud.id && QFileInfo(object.pathAbsolute).isFile());
}

void RestoreTheme(const Window::Theme::Object &object) {
	using namespace Window::Theme;
	if (IsEmbeddedTheme(object.pathAbsolute)) {
		ApplyDefaultWithPath(object.pathAbsolute);
	} else if (!Apply(object.pathAbsolute)) {
		return;
	}
	KeepApplied();
}

[[nodiscard]] QByteArray ThemeBlocked() {
	return App().passcodeLocked()
		? Error(u"application is locked"_q)
		: Window::Theme::Background()->editingTheme()
		? Error(u"theme editor is open"_q)
		: QByteArray();
}

[[nodiscard]] QByteArray HandleTheme() {
	using namespace Window::Theme;
	if (App().passcodeLocked()) {
		return Error(u"application is locked"_q);
	}
	const auto &current = Background()->themeObject();
	auto object = QJsonObject();
	object.insert(u"ok"_q, true);
	object.insert(u"path"_q, current.pathAbsolute);
	object.insert(u"embedded"_q, IsEmbeddedTheme(current.pathAbsolute));
	object.insert(u"night"_q, IsNightMode());
	object.insert(u"editing"_q, Background()->editingTheme().has_value());
	if (const auto id = current.cloud.id) {
		object.insert(u"cloud"_q, QString::number(id));
	}
	return Pack(object);
}

[[nodiscard]] QByteArray HandleThemeApply(const QString &argument) {
	using namespace Window::Theme;
	if (const auto blocked = ThemeBlocked(); !blocked.isNull()) {
		return blocked;
	}
	const auto decoded = QByteArray::fromBase64Encoding(
		argument.toLatin1(),
		QByteArray::Base64Encoding
			| QByteArray::AbortOnBase64DecodingErrors);
	if (!decoded) {
		return Error(u"theme path must be base64 of a UTF-8 path"_q);
	}
	// A NUL would pass the extension check below and be cut off by open().
	const auto path = QString::fromUtf8(*decoded);
	const auto broken = path.isEmpty()
		|| (path.toUtf8() != *decoded)
		|| ranges::any_of(path, [](QChar ch) { return ch.unicode() < 0x20; });
	if (broken) {
		return Error(u"theme path must be base64 of a UTF-8 path"_q);
	} else if (!HasThemeExtension(path)) {
		return Error(u"theme file name must end with "
			u".tdesktop-theme or .tdesktop-palette"_q);
	}
	const auto info = QFileInfo(path);
	if (path.startsWith(u":"_q) || !info.isAbsolute()) {
		return Error(u"theme path must be an absolute file path"_q);
	} else if (!info.isFile()) {
		// Also keeps a fifo or a device from blocking the main thread.
		return Error(u"theme file not found"_q);
	} else if (info.size() > kThemeFileSizeLimit) {
		return Error(u"theme file is too large"_q);
	}
	const auto was = Background()->themeObject();
	if (!Apply(path)) {
		return Error(u"could not load the theme file"_q);
	}
	KeepApplied();
	const auto now = Background()->themeObject();
	if (now.pathAbsolute != was.pathAbsolute && ThemeRestorable(was)) {
		ShowUndoToast(u"Theme applied: "_q + ThemeName(now), [=] {
			RestoreTheme(was);
		});
	}
	auto object = QJsonObject();
	object.insert(u"ok"_q, true);
	object.insert(u"path"_q, now.pathAbsolute);
	return Pack(object);
}

[[nodiscard]] QByteArray HandleThemeReset() {
	using namespace Window::Theme;
	if (const auto blocked = ThemeBlocked(); !blocked.isNull()) {
		return blocked;
	}
	const auto was = Background()->themeObject();
	const auto target = IsNightMode() ? NightThemePath() : QString();
	const auto changed = (was.pathAbsolute != target) || (was.cloud.id != 0);
	if (changed) {
		ResetToSomeDefault();
		KeepApplied();
		if (ThemeRestorable(was)) {
			ShowUndoToast(u"Theme reset to default."_q, [=] {
				RestoreTheme(was);
			});
		}
	}
	auto object = QJsonObject();
	object.insert(u"ok"_q, true);
	object.insert(u"path"_q, Background()->themeObject().pathAbsolute);
	object.insert(u"changed"_q, changed);
	return Pack(object);
}

} // namespace

QByteArray HandleExternalControl(
		const QString &command,
		not_null<QObject*> context,
		Fn<void(QByteArray)> reply) {
	if (!IsAppLaunched()) {
		return Error(u"application is not launched"_q);
	} else if (!AutomationEnabled()) {
		if (App().passcodeLocked()) {
			return Error(u"application is locked"_q);
		}
		RequestEnableAutomation();
		return Error(u"local automation is disabled — confirm in the "
			u"Telegram window to enable"_q);
	} else if (command == u"automation-off"_q) { // TEMP test helper.
		Core::App().settings().writePref<bool>(kAutomationKey, false);
		auto object = QJsonObject();
		object.insert(u"ok"_q, true);
		return Pack(object);
	} else if (command == u"ping"_q) {
		auto object = QJsonObject();
		object.insert(u"ok"_q, true);
		object.insert(u"result"_q, u"pong"_q);
		return Pack(object);
	} else if (command == u"windows"_q) {
		return HandleWindows();
	} else if (command.startsWith(u"activate:"_q)) {
		return HandleActivate(command.mid(9).toInt());
	} else if (command == u"cycle"_q) {
		return HandleCycle();
	} else if (command == u"lock"_q) {
		return HandleLock();
	} else if (command.startsWith(u"folder"_q)) {
		return HandleFoldersControl(command, context, std::move(reply));
	} else if (command == u"notifications"_q) {
		return HandleNotifications(std::nullopt);
	} else if (command == u"notifications-toggle"_q) {
		return HandleNotifications(!App().settings().desktopNotify());
	} else if (command == u"notifications-enable"_q) {
		return HandleNotifications(true);
	} else if (command == u"notifications-disable"_q) {
		return HandleNotifications(false);
	} else if (command == u"update-check"_q) {
		return HandleUpdateCheck(context, std::move(reply));
	} else if (command == u"proxies"_q) {
		return HandleProxyList();
	} else if (command == u"proxy-status"_q) {
		return HandleProxyStatus();
	} else if (command == u"proxy-check"_q
			|| command.startsWith(u"proxy-check:"_q)) {
		return HandleProxyCheck(command.mid(12), context, std::move(reply));
	} else if (command.startsWith(u"proxy-add:"_q)) {
		return HandleProxyAdd(command.mid(10));
	} else if (command.startsWith(u"proxy-remove:"_q)) {
		return HandleProxyRemove(command.mid(13));
	} else if (command.startsWith(u"proxy-use:"_q)) {
		return HandleProxyUse(command.mid(10));
	} else if (command == u"proxy-next"_q) {
		return HandleProxyNext();
	} else if (command == u"proxy-toggle"_q) {
		return HandleProxyMode(App().settings().proxy().isEnabled()
			? MTP::ProxyData::Settings::Disabled
			: MTP::ProxyData::Settings::Enabled);
	} else if (command == u"proxy-enable"_q) {
		return HandleProxyMode(MTP::ProxyData::Settings::Enabled);
	} else if (command == u"proxy-disable"_q) {
		return HandleProxyMode(MTP::ProxyData::Settings::Disabled);
	} else if (command == u"proxy-system"_q) {
		return HandleProxyMode(MTP::ProxyData::Settings::System);
	} else if (command == u"theme"_q) {
		return HandleTheme();
	} else if (command.startsWith(u"theme-apply:"_q)) {
		return HandleThemeApply(command.mid(12));
	} else if (command == u"theme-reset"_q) {
		return HandleThemeReset();
	}
	return Error(u"unknown control command"_q);
}

} // namespace Core
