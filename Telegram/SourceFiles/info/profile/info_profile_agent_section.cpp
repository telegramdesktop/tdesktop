/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "info/profile/info_profile_agent_section.h"

#include "api/api_agent_providers.h"
#include "apiwrap.h"
#include "base/unique_qptr.h"
#include "base/weak_ptr.h"
#include "chat_helpers/compose/compose_show.h"
#include "data/data_user.h"
#include "info/profile/info_profile_agent_connect_box.h"
#include "info/profile/info_profile_icon.h"
#include "info/info_controller.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "mtproto/mtproto_response.h"
#include "ui/layers/generic_box.h"
#include "ui/widgets/menu/menu_add_action_callback.h"
#include "ui/widgets/menu/menu_add_action_callback_factory.h"
#include "ui/widgets/box_content_divider.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/popup_menu.h"
#include "ui/wrap/slide_wrap.h"
#include "ui/wrap/vertical_blocks.h"
#include "ui/wrap/vertical_layout.h"
#include "ui/ui_utility.h"
#include "ui/vertical_list.h"
#include "window/window_session_controller.h"
#include "styles/style_info.h"
#include "styles/style_info_profile_actions.h"
#include "styles/style_menu_icons.h"
#include "styles/style_widgets.h"

namespace Info::Profile {
namespace {

[[nodiscard]] rpl::producer<bool> AgentKeysShownValue(
		not_null<UserData*> bot,
		Fn<bool(int)> keys) {
	const auto agent = &bot->session().api().agentProviders();
	return rpl::combine(
		agent->isAgentBotValue(bot),
		agent->settingsValue()
	) | rpl::map([=](bool agentBot, const Api::AgentSettings &settings) {
		return agentBot
			&& settings.loaded
			&& !settings.noAccess
			&& keys(int(settings.keys.size()));
	}) | rpl::distinct_until_changed();
}

[[nodiscard]] not_null<Ui::SlideWrap<Ui::VerticalLayout>*> AddAgentWrap(
		Ui::VerticalBlocks blocks,
		rpl::producer<bool> shown) {
	const auto parent = blocks.layout();
	auto wrap = object_ptr<Ui::SlideWrap<Ui::VerticalLayout>>(
		parent,
		object_ptr<Ui::VerticalLayout>(parent));
	const auto raw = wrap.data();
	raw->setDuration(st::infoSlideDuration)->toggleOn(std::move(shown));

	// Layout insertion shows even wrappers whose initial toggle is off.
	raw->shownValue(
	) | rpl::filter([=](bool visible) {
		return visible && !raw->toggled();
	}) | rpl::on_next([=] {
		raw->finishAnimating();
	}, raw->lifetime());

	blocks.add(Ui::VerticalBlocks::Part{
		.widget = std::move(wrap),
		.shown = raw->toggledValue(),
	});
	return raw;
}

[[nodiscard]] Fn<void()> ConnectBoxOpener(
		not_null<Controller*> controller,
		not_null<UserData*> bot) {
	const auto window = controller->parentController();
	return [=] {
		window->show(Box(AgentConnectBox, window, bot));
	};
}

[[nodiscard]] Api::AgentProvider LookupProvider(
		const Api::AgentCatalog &catalog,
		const QString &id) {
	const auto &providers = catalog.providers;
	const auto i = ranges::find(providers, id, &Api::AgentProvider::id);
	return (i != end(providers))
		? *i
		: Api::AgentProvider{ .id = id, .title = id };
}

[[nodiscard]] AgentProviderRowColumns ProfileRowColumns() {
	const auto &st = st::infoSharedMediaButton;
	return {
		.iconLeft = st::infoAgentProviderIconLeft,
		.textLeft = st.padding.left(),
		.textRight = (st.padding.right()
			+ st.toggleSkip
			+ st::infoAgentProviderCheck.width()),
	};
}

[[nodiscard]] not_null<Ui::RpWidget*> AddProviderCheck(
		not_null<Ui::RpWidget*> row) {
	const auto check = Ui::CreateChild<Ui::RpWidget>(row.get());
	check->resize(st::infoAgentProviderCheck.size());
	check->setAttribute(Qt::WA_TransparentForMouseEvents);
	check->paintRequest(
	) | rpl::on_next([=] {
		auto p = QPainter(check);
		st::infoAgentProviderCheck.paint(p, 0, 0, check->width());
	}, check->lifetime());
	row->sizeValue(
	) | rpl::on_next([=](QSize size) {
		check->moveToRight(
			st::infoSharedMediaButton.toggleSkip,
			(size.height() - check->height()) / 2,
			size.width());
	}, check->lifetime());
	check->hide();
	return check;
}

class ProvidersList final : public base::has_weak_ptr {
public:
	ProvidersList(
		not_null<Ui::VerticalLayout*> container,
		not_null<UserData*> bot,
		std::shared_ptr<ChatHelpers::Show> show);

private:
	struct Row {
		QString id;
		not_null<Ui::RippleButton*> button;
		not_null<Ui::RpWidget*> check;
	};

	void rebuild(
		const std::vector<QString> &ids,
		const Api::AgentCatalog &catalog);
	void refreshChecks();
	void clicked(
		const QString &id,
		not_null<Ui::RippleButton*> button,
		Qt::MouseButton mouse);
	void showMenu(const QString &id, not_null<Ui::RippleButton*> button);
	void switchTo(const QString &id);
	void finishSwitch(const QString &id);
	void disconnect(const QString &id);
	void failed(Api::AgentError reason, const MTP::Error &error);
	[[nodiscard]] QString displayedActive() const;

	const not_null<Ui::VerticalLayout*> _container;
	const not_null<Main::Session*> _session;
	const not_null<Api::AgentProviders*> _agent;
	const std::shared_ptr<ChatHelpers::Show> _show;
	std::vector<Row> _rows;
	QString _switching;
	base::unique_qptr<Ui::PopupMenu> _menu;
	rpl::lifetime _lifetime;

};

ProvidersList::ProvidersList(
	not_null<Ui::VerticalLayout*> container,
	not_null<UserData*> bot,
	std::shared_ptr<ChatHelpers::Show> show)
: _container(container)
, _session(&bot->session())
, _agent(&bot->session().api().agentProviders())
, _show(std::move(show)) {
	auto idsValue = _agent->settingsValue(
	) | rpl::map([](const Api::AgentSettings &settings) {
		return ranges::views::all(
			settings.keys
		) | ranges::views::transform(
			&Api::AgentProviderKey::provider
		) | ranges::to_vector;
	}) | rpl::filter([](const std::vector<QString> &ids) {
		return !ids.empty();
	}) | rpl::distinct_until_changed();

	rpl::combine(
		std::move(idsValue),
		_agent->catalogValue()
	) | rpl::on_next([=](
			const std::vector<QString> &ids,
			const Api::AgentCatalog &catalog) {
		rebuild(ids, catalog);
	}, _lifetime);

	_agent->settingsValue(
	) | rpl::on_next([=] {
		refreshChecks();
	}, _lifetime);
}

void ProvidersList::rebuild(
		const std::vector<QString> &ids,
		const Api::AgentCatalog &catalog) {
	_rows.clear();
	_container->clear();
	for (const auto &id : ids) {
		const auto button = _container->add(
			MakeAgentProviderRow(
				_container,
				_session,
				LookupProvider(catalog, id),
				ProfileRowColumns()),
			style::margins(),
			style::al_justify);
		button->setAcceptBoth();
		button->addClickHandler([=](Qt::MouseButton mouse) {
			clicked(id, button, mouse);
		});
		_rows.push_back({
			.id = id,
			.button = button,
			.check = AddProviderCheck(button),
		});
	}
	_container->resizeToWidth(_container->widthNoMargins());
	refreshChecks();
}

void ProvidersList::refreshChecks() {
	const auto several = (_agent->settings().keys.size() > 1);
	const auto active = displayedActive();
	for (const auto &row : _rows) {
		row.check->setVisible(several && (row.id == active));
	}
}

void ProvidersList::clicked(
		const QString &id,
		not_null<Ui::RippleButton*> button,
		Qt::MouseButton mouse) {
	if (mouse == Qt::LeftButton && _agent->settings().keys.size() > 1) {
		switchTo(id);
	} else if (mouse == Qt::LeftButton || mouse == Qt::RightButton) {
		showMenu(id, button);
	}
}

void ProvidersList::showMenu(
		const QString &id,
		not_null<Ui::RippleButton*> button) {
	_menu = base::make_unique_q<Ui::PopupMenu>(
		button,
		st::popupMenuWithIcons);
	Ui::Menu::CreateAddActionCallback(_menu)({
		.text = tr::lng_box_delete(tr::now),
		.handler = crl::guard(this, [=] { disconnect(id); }),
		.icon = &st::menuIconDeleteAttention,
		.isAttention = true,
	});
	_menu->popup(QCursor::pos());
}

void ProvidersList::switchTo(const QString &id) {
	if (id == displayedActive()) {
		return;
	}
	_switching = id;
	refreshChecks();
	const auto done = [=] {
		finishSwitch(id);
	};
	const auto fail = [=](Api::AgentError reason, const MTP::Error &error) {
		finishSwitch(id);
		failed(reason, error);
	};
	_agent->setActiveProvider(
		id,
		crl::guard(this, done),
		crl::guard(this, fail));
}

void ProvidersList::finishSwitch(const QString &id) {
	if (_switching == id) {
		_switching = QString();
		refreshChecks();
	}
}

void ProvidersList::disconnect(const QString &id) {
	const auto fail = [=](Api::AgentError reason, const MTP::Error &error) {
		failed(reason, error);
	};
	_agent->disconnectProvider(id, nullptr, crl::guard(this, fail));
}

void ProvidersList::failed(Api::AgentError reason, const MTP::Error &error) {
	if (reason == Api::AgentError::KeyMissing) {
		_agent->reloadSettings();
	} else if (reason != Api::AgentError::NoAccess) {
		MTP::ShowErrorFallback(_show, error);
	}
}

QString ProvidersList::displayedActive() const {
	return _switching.isEmpty()
		? _agent->settings().activeProvider
		: _switching;
}

void AddProvidersSection(
		Ui::VerticalBlocks blocks,
		not_null<Controller*> controller,
		not_null<UserData*> bot) {
	const auto raw = AddAgentWrap(
		blocks,
		AgentKeysShownValue(bot, [](int count) { return count > 0; }));
	const auto inner = raw->entity();

	// A blocks separator would also divide non-agent bot profiles.
	Ui::AddSkip(inner, st::infoProfileSkip);
	Ui::AddDivider(inner);
	Ui::AddSkip(inner, st::infoProfileSkip);

	const auto rows = inner->add(object_ptr<Ui::VerticalLayout>(inner));
	const auto add = inner->add(object_ptr<Ui::SettingsButton>(
		inner,
		tr::lng_agent_add_another(),
		st::infoSharedMediaButton));
	object_ptr<FloatingIcon>(
		add,
		st::infoAgentAddProviderIcon,
		st::infoSharedMediaButtonIconPosition);
	add->setClickedCallback(ConnectBoxOpener(controller, bot));

	if (bot->botInfo->hasMainApp) {
		const auto skip = st::infoProfileSkip;
		const auto divider = inner->add(
			object_ptr<Ui::SlideWrap<Ui::BoxContentDivider>>(
				inner,
				object_ptr<Ui::BoxContentDivider>(inner),
				QMargins{ 0, skip, 0, skip }));
		divider->setDuration(st::infoSlideDuration);
		divider->toggleOn(AgentKeysShownValue(bot, [](int count) {
			return count == 1;
		}));
	}

	const auto show = controller->uiShow();
	raw->toggledValue(
	) | rpl::filter(
		rpl::mappers::_1
	) | rpl::take(1) | rpl::on_next([=] {
		raw->lifetime().make_state<ProvidersList>(rows, bot, show);
	}, raw->lifetime());

	blocks.addNote({
		.text = tr::lng_agent_delete_hint(tr::marked),
		.shown = AgentKeysShownValue(bot, [](int count) {
			return count > 1;
		}),
	});
}

} // namespace

void AddAgentBotSections(
		Ui::VerticalBlocks blocks,
		not_null<Controller*> controller,
		not_null<UserData*> bot) {
	const auto raw = AddAgentWrap(
		blocks,
		AgentKeysShownValue(bot, [](int count) { return !count; }));
	const auto inner = raw->entity();
	const auto button = inner->add(
		object_ptr<Ui::RoundButton>(
			inner,
			tr::lng_agent_add_key(),
			st::infoOpenApp),
		st::infoOpenAppMargin,
		style::al_justify);
	button->setFullRadius(true);
	button->setClickedCallback(ConnectBoxOpener(controller, bot));

	const auto agent = &bot->session().api().agentProviders();
	agent->isAgentBotValue(
		bot
	) | rpl::filter(rpl::mappers::_1) | rpl::on_next([=] {
		agent->requestSettings();
	}, raw->lifetime());
	AgentKeysShownValue(bot, [](int) {
		return true;
	}) | rpl::filter(rpl::mappers::_1) | rpl::take(1) | rpl::on_next([=] {
		if (!agent->catalog().loaded) {
			agent->requestCatalog();
		}
	}, raw->lifetime());

	blocks.addNote({
		.text = tr::lng_agent_add_key_about(tr::marked),
		.shown = raw->toggledValue(),
	});
	AddProvidersSection(blocks, controller, bot);
}

} // namespace Info::Profile
