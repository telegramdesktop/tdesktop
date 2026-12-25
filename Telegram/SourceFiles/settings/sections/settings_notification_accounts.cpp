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
#include "ui/widgets/buttons.h"
#include "ui/widgets/checkbox.h"
#include "ui/wrap/slide_wrap.h"
#include "ui/wrap/vertical_layout.h"
#include "ui/vertical_list.h"
#include "window/notifications_manager.h"

#include "styles/style_edit_peer_members.h"
#include "styles/style_settings.h"
#include "styles/style_userpic_button.h"
#include "styles/style_window.h"

namespace Settings {
namespace {

using ListWrap = Ui::SlideWrap<Ui::VerticalLayout>;

void FillAccounts(not_null<ListWrap*> section) {
	const auto container = section->entity();
	auto &notifications = Core::App().notifications();
	auto &lifetime = container->lifetime();
	const auto status = lifetime.make_state<rpl::variable<QString>>();
	const auto [button, toggle, check] = SetupSplitToggle(
		container,
		tr::lng_settings_show_from(),
		nullptr,
		false,
		status->value());
	const auto wrap = container->add(
		object_ptr<ListWrap>(
			container,
			object_ptr<Ui::VerticalLayout>(container)));
	Ui::AddSkip(container);
	Ui::AddDivider(container);
	Ui::AddSkip(container);
	wrap->toggle(false, anim::type::instant);
	button->setClickedCallback([=] {
		wrap->toggle(!wrap->toggled(), anim::type::normal);
	});
	toggle->setClickedCallback([=, &notifications] {
		notifications.selectAccounts(nullptr, !check->checked());
	});

	const auto list = wrap->entity();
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
		check->setChecked(!names.empty(), anim::type::normal);
		*status = names.empty()
			? tr::lng_settings_notify_active_only(tr::now)
			: (names.size() == count)
			? tr::lng_settings_notify_all(tr::now)
			: names.join(u", "_q);
	};
	const auto selectionChanges = [&notifications] {
		using Change = Window::Notifications::ChangeType;
		return notifications.settingsChanged(
		) | rpl::filter(rpl::mappers::_1 == Change::AccountSelection);
	};
	selectionChanges() | rpl::on_next(update, container->lifetime());
	const auto rebuild = [=, &notifications] {
		list->clear();
		for (const auto &account : Core::App().domain().orderedAccounts()) {
			const auto session = account->maybeSession();
			if (!session) {
				continue;
			}
			auto name = Info::Profile::NameValue(session->user());
			const auto leading = st::settingsNotificationType.padding.left();
			const auto photoWidth = st::chatSwitchUserpicSmall.size.width();
			const auto indent = (leading + photoWidth) / 2;
			const auto row = list->add(
				object_ptr<Ui::SettingsButton>(
					list,
					rpl::duplicate(name),
					st::settingsButton));
			auto padding = row->st().padding;
			padding.setLeft(indent + leading);
			padding.setRight(st::rightsButtonToggleWidth);
			row->setPaddingOverride(padding);
			const auto photo = Ui::CreateChild<Ui::UserpicButton>(
				row,
				session->user(),
				st::chatSwitchUserpicSmall);
			photo->setAttribute(Qt::WA_TransparentForMouseEvents);
			const auto marker = Ui::CreateChild<Ui::RpWidget>(row);
			marker->setAttribute(Qt::WA_TransparentForMouseEvents);
			auto &life = marker->lifetime();
			const auto view = life.make_state<Ui::RoundCheckView>(
				st::defaultCheck,
				notifications.accountSelected(session),
				[=] { marker->update(); });
			marker->resize(view->getSize());
			marker->paintOn([=](QPainter &p) {
				view->paint(p, 0, 0, marker->width());
			});
			row->sizeValue() | rpl::on_next([=](QSize size) {
				photo->moveToLeft(
					leading,
					(size.height() - photo->height()) / 2);
				const auto right = st::settingsNotificationType.toggleSkip
					+ (check->getSize().width() - marker->width()) / 2;
				marker->moveToRight(
					right,
					(size.height() - marker->height()) / 2);
			}, row->lifetime());
			row->setClickedCallback([=, &notifications] {
				notifications.selectAccounts(session, !view->checked());
			});
			selectionChanges() | rpl::on_next([=, &notifications] {
				view->setChecked(
					notifications.accountSelected(session),
					anim::type::normal);
			}, row->lifetime());
			std::move(name) | rpl::on_next(update, row->lifetime());
		}
		section->toggle(list->count() > 1, anim::type::instant);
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
	check->finishAnimating();
}

} // namespace

void BuildNotificationAccounts(Builder::SectionBuilder &builder) {
	builder.add(
		[](const Builder::WidgetContext &ctx) {
		auto content = object_ptr<ListWrap>(
			ctx.container,
			object_ptr<Ui::VerticalLayout>(ctx.container));
		FillAccounts(content.data());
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
