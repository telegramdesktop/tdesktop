/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "settings/sections/settings_notification_accounts.h"

#include "core/application.h"
#include "data/data_user.h"
#include "info/profile/info_profile_values.h"
#include "lang/lang_keys.h"
#include "main/main_account.h"
#include "main/main_domain.h"
#include "main/main_session.h"
#include "settings/settings_builder.h"
#include "settings/settings_notifications_common.h"
#include "ui/controls/userpic_button.h"
#include "ui/layers/generic_box.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/checkbox.h"
#include "ui/wrap/slide_wrap.h"
#include "ui/wrap/vertical_layout.h"
#include "ui/vertical_list.h"
#include "window/notifications_manager.h"
#include "window/window_session_controller.h"

#include "styles/style_layers.h"
#include "styles/style_settings.h"
#include "styles/style_settings_notifications.h"
#include "styles/style_userpic_button.h"
#include "styles/style_window.h"

namespace Settings {
namespace {

using ListWrap = Ui::SlideWrap<Ui::VerticalLayout>;

void NotificationAccountsBox(not_null<Ui::GenericBox*> box) {
	box->setTitle(tr::lng_settings_show_from());
	enum class Mode { Active, All, Custom };
	const auto group = std::make_shared<Ui::RadioenumGroup<Mode>>();
	const auto padding = st::boxRowPadding
		+ QMargins(0, 0, 0, st::boxOptionListSkip);
	const auto add = [&](Mode mode, const QString &label) {
		box->addRow(
			object_ptr<Ui::Radioenum<Mode>>(
				box,
				group,
				mode,
				label,
				st::defaultBoxCheckbox),
			padding);
	};
	const auto list = box->verticalLayout();
	Ui::AddSkip(list);
	add(Mode::Active, tr::lng_settings_notify_active_only(tr::now));
	add(Mode::All, tr::lng_settings_notify_all(tr::now));

	Ui::AddDivider(list);
	Ui::AddSkip(list, st::boxOptionListSkip);
	const auto checks = box->lifetime().make_state<
		base::flat_map<uint64, Ui::Checkbox*>>();
	const auto update = [=] {
		const auto count = ranges::count_if(*checks, [](const auto &entry) {
			return entry.second->checked();
		});
		group->setValue(!count
			? Mode::Active
			: (count == checks->size())
			? Mode::All
			: Mode::Custom);
	};
	auto &domain = Core::App().domain();
	const auto close = [=] { box->closeBox(); };
	domain.accountsChanges() | rpl::on_next(close, box->lifetime());
	for (const auto &account : domain.orderedAccounts()) {
		account->sessionChanges() | rpl::on_next(close, box->lifetime());
		const auto session = account->maybeSession();
		if (!session) {
			continue;
		}
		const auto check = box->addRow(
			object_ptr<Ui::Checkbox>(
				box,
				Info::Profile::NameValue(session->user()),
				Core::App().notifications().accountSelected(session),
				st::notificationAccountCheckbox),
			padding);
		const auto photo = Ui::CreateChild<Ui::UserpicButton>(
			check,
			session->user(),
			st::chatSwitchUserpicSmall);
		photo->setAttribute(Qt::WA_TransparentForMouseEvents);
		check->sizeValue() | rpl::on_next([=](QSize size) {
			const auto left = check->checkRect().x()
				+ check->checkRect().width()
				+ st::defaultBoxCheckbox.textPosition.x();
			photo->moveToLeft(left, (size.height() - photo->height()) / 2);
		}, check->lifetime());
		checks->emplace(session->uniqueId(), check);
		check->checkedChanges() | rpl::on_next(update, check->lifetime());
	}
	update();
	group->setChangedCallback([=](Mode mode) {
		if (mode != Mode::Custom) {
			for (const auto &[id, check] : *checks) {
				check->setChecked(
					mode == Mode::All,
					Ui::Checkbox::NotifyAboutChange::DontNotify);
			}
		}
	});
	box->addButton(tr::lng_box_done(), [=] {
		Core::App().notifications().selectAccounts([=](auto session) {
			return checks->find(session->uniqueId())->second->checked();
		});
		box->closeBox();
	});
	box->addButton(tr::lng_cancel(), close);
}

void FillAccounts(
		not_null<ListWrap*> section,
		not_null<Window::SessionController*> controller) {
	const auto container = section->entity();
	auto &notifications = Core::App().notifications();
	auto &lifetime = container->lifetime();
	const auto status = lifetime.make_state<rpl::variable<QString>>();
	const auto button = AddNotificationButton(
		container,
		tr::lng_settings_show_from(),
		nullptr,
		status->value());
	const auto arrow = Ui::CreateChild<Ui::IconButton>(
		button.get(),
		st::backButton);
	arrow->setIconOverride(
		&st::settingsPremiumArrow,
		&st::settingsPremiumArrowOver);
	arrow->setAttribute(Qt::WA_TransparentForMouseEvents);
	button->sizeValue() | rpl::on_next([=](QSize size) {
		const auto &shift = st::settingsPremiumArrowShift;
		arrow->moveToRight(
			-shift.x(),
			shift.y() + (size.height() - arrow->height()) / 2);
	}, arrow->lifetime());
	button->setClickedCallback([=] {
		controller->show(Box(NotificationAccountsBox));
	});
	Ui::AddSkip(container);
	Ui::AddDivider(container);
	Ui::AddSkip(container);

	const auto update = [=, &notifications] {
		auto names = QStringList();
		auto count = 0;
		for (const auto &account : Core::App().domain().orderedAccounts()) {
			if (const auto session = account->maybeSession()) {
				++count;
				if (notifications.accountSelected(session)) {
					names.push_back(session->user()->name());
				}
			}
		}
		section->toggle(count > 1, anim::type::instant);
		*status = names.empty()
			? tr::lng_settings_notify_active_only(tr::now)
			: (names.size() == count)
			? tr::lng_settings_notify_all(tr::now)
			: names.join(u", "_q);
	};
	using Change = Window::Notifications::ChangeType;
	notifications.settingsChanged(
	) | rpl::filter([](Change change) {
		return change == Change::AccountSelection;
	}) | rpl::on_next(update, lifetime);
	const auto names = lifetime.make_state<rpl::lifetime>();
	const auto rebuild = [=] {
		names->destroy();
		for (const auto &account : Core::App().domain().orderedAccounts()) {
			if (const auto session = account->maybeSession()) {
				auto name = Info::Profile::NameValue(session->user());
				std::move(name) | rpl::on_next(update, *names);
			}
		}
		update();
	};
	const auto watching = container->lifetime().make_state<rpl::lifetime>();
	rpl::single(rpl::empty) | rpl::then(
		Core::App().domain().accountsChanges()
	) | rpl::on_next([=] {
		watching->destroy();
		for (const auto &[index, account] : Core::App().domain().accounts()) {
			account->sessionChanges() | rpl::on_next(rebuild, *watching);
		}
		rebuild();
	}, container->lifetime());
}

} // namespace

void BuildNotificationAccounts(Builder::SectionBuilder &builder) {
	builder.add(
		[](const Builder::WidgetContext &ctx) {
		auto content = object_ptr<ListWrap>(
			ctx.container,
			object_ptr<Ui::VerticalLayout>(ctx.container));
		FillAccounts(content.data(), ctx.controller);
		return Builder::SectionBuilder::WidgetToAdd{
			.widget = std::move(content),
		};
	},
		[] {
		const auto &accounts = Core::App().domain().accounts();
		const auto count = ranges::count_if(accounts, [](const auto &entry) {
			return entry.account->sessionExists();
		});
		if (count < 2) {
			return Builder::SearchEntry{};
		}
		return Builder::SearchEntry{
			.id = u"notifications/accounts"_q,
			.title = tr::lng_settings_show_from(tr::now),
			.keywords = { u"accounts"_q, u"notifications"_q },
		};
	});
}

} // namespace Settings
