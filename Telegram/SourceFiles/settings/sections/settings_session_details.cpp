/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "settings/sections/settings_session_details.h"

#include "base/unixtime.h"
#include "lang/lang_keys.h"
#include "settings/sections/settings_active_sessions.h"
#include "settings/settings_common.h"
#include "ui/layers/generic_box.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/labels.h"
#include "ui/wrap/vertical_layout.h"
#include "ui/vertical_list.h"

#include "styles/style_layers.h"
#include "styles/style_menu_icons.h"
#include "styles/style_settings.h"
#include "styles/style_settings_active_sessions.h"

namespace Settings {
namespace {

constexpr auto kWebApiId = 2496;
constexpr auto kDesktopApiId = 2040;
constexpr auto kNoCallsApiId = 22;

void AddPermission(
		not_null<Ui::VerticalLayout*> container,
		rpl::producer<QString> title,
		rpl::producer<QString> description,
		const style::icon &icon,
		rpl::producer<bool> enabled,
		Fn<void(bool)> change) {
	const auto button = AddButtonWithIcon(
		container,
		std::move(title),
		st::sessionPermission,
		{ .icon = &icon, .type = IconType::Simple });
	button->toggleOn(std::move(enabled), true);
	button->setClickedCallback([=] { change(!button->toggled()); });
	const auto about = Ui::CreateChild<Ui::FlatLabel>(
		button,
		std::move(description),
		st::sessionPermissionAbout);
	about->setAttribute(Qt::WA_TransparentForMouseEvents);
	button->sizeValue() | rpl::on_next([=](QSize size) {
		const auto left = st::sessionPermission.padding.left();
		const auto right = st::sessionPermissionRight;
		about->resizeToWidth(size.width() - left - right);
		about->moveToLeft(
			left,
			size.height() - st::sessionPermissionBottom - about->height(),
			size.width());
	}, about->lifetime());
}

} // namespace

void SessionInfoBox(
		not_null<Ui::GenericBox*> box,
		const Api::Authorizations::Entry &data,
		SessionActions actions) {
	box->setStyle(data.hash ? st::sessionDetailsBox : st::sessionCurrentBox);
	box->setWidth(st::boxWideWidth);
	box->setNoContentMargin(true);
	box->addTopButton(st::boxTitleClose, [=] { box->closeBox(); });
	AddSessionCover(box, data);

	box->addRow(
		object_ptr<Ui::FlatLabel>(
			box,
			rpl::single(data.name.isEmpty() ? data.platform : data.name),
			st::sessionBigName),
		style::al_top);

	box->addRow(
		object_ptr<Ui::FlatLabel>(
			box,
			data.hash
				? rpl::single(
					langDateTimeFull(base::unixtime::parse(data.activeTime)))
				: tr::lng_status_online(),
			st::sessionDateLabel),
		style::margins(0, 0, 0, st::sessionDateSkip),
		style::al_top);

	const auto container = box->verticalLayout();
	Ui::AddSkip(container);
	Ui::AddDivider(container);
	Ui::AddSkip(container);

	AddSessionInfoRow(
		container,
		tr::lng_sessions_application(),
		data.info,
		st::menuIconDevices);
	AddSessionInfoRow(
		container,
		tr::lng_sessions_system(),
		data.system,
		st::menuIconInfo);
	AddSessionInfoRow(
		container,
		tr::lng_sessions_ip(),
		data.ip,
		st::menuIconIpAddress);
	AddSessionInfoRow(
		container,
		tr::lng_sessions_location_by_ip(),
		data.location,
		st::menuIconAddress);

	Ui::AddSkip(container);

	const auto hash = data.hash;
	if (!data.incomplete) {
		using Entry = Api::Authorizations::Entry;
		const auto entry = box->lifetime().make_state<
			rpl::variable<Entry>>(data);
		std::move(actions.updates) | rpl::on_next([=](
				const Api::Authorizations::List &list) {
			const auto i = ranges::find(list, hash, &Entry::hash);
			if (i != end(list)) {
				*entry = *i;
			} else if (hash) {
				box->closeBox();
			}
		}, box->lifetime());
		std::move(actions.errors) | rpl::on_next([=](uint64 id) {
			if (id == hash) {
				box->uiShow()->showToast(
					tr::lng_sessions_setting_failed(tr::now));
			}
		}, box->lifetime());
		Ui::AddDivider(container);
		Ui::AddSkip(container);
		if (!hash
			|| (data.apiId != kDesktopApiId && data.apiId != kWebApiId)) {
			AddPermission(
				container,
				tr::lng_settings_secret_chats(),
				tr::lng_settings_accept_secret_chats(),
				st::menuIconLock,
				entry->value() | rpl::map([](const Entry &data) {
					return !data.secretChatsDisabled;
				}),
				std::move(actions.secretChats));
		}
		if (data.apiId != kNoCallsApiId) {
			AddPermission(
				container,
				tr::lng_settings_calls(),
				tr::lng_settings_call_accept_calls(),
				st::menuIconCallsReceive,
				entry->value() | rpl::map([](const Entry &data) {
					return !data.callsDisabled;
				}),
				std::move(actions.calls));
		}
	}
	if (hash) {
		const auto terminate = std::move(actions.terminate);
		box->addButton(
			tr::lng_sessions_terminate(),
			[=] {
				const auto weak = base::make_weak(box.get());
				terminate(hash);
				if (weak) {
					box->closeBox();
				}
			},
			st::sessionTerminateButton)->setFullRadius(true);
	}
}

} // namespace Settings
