/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "info/profile/info_profile_agent_section.h"

#include "api/api_agent_providers.h"
#include "apiwrap.h"
#include "data/data_user.h"
#include "info/profile/info_profile_agent_connect_box.h"
#include "info/info_controller.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "ui/layers/generic_box.h"
#include "ui/widgets/buttons.h"
#include "ui/wrap/slide_wrap.h"
#include "ui/wrap/vertical_blocks.h"
#include "ui/wrap/vertical_layout.h"
#include "window/window_session_controller.h"
#include "styles/style_info.h"
#include "styles/style_info_profile_actions.h"

namespace Info::Profile {
namespace {

[[nodiscard]] rpl::producer<bool> AddKeyShownValue(not_null<UserData*> bot) {
	const auto agent = &bot->session().api().agentProviders();
	return rpl::combine(
		agent->isAgentBotValue(bot),
		agent->settingsValue()
	) | rpl::map([](bool agentBot, const Api::AgentSettings &settings) {
		return agentBot
			&& settings.loaded
			&& !settings.noAccess
			&& settings.keys.empty();
	}) | rpl::distinct_until_changed();
}

} // namespace

void AddAgentBotSections(
		Ui::VerticalBlocks blocks,
		not_null<Controller*> controller,
		not_null<UserData*> bot) {
	const auto parent = blocks.layout();
	auto wrap = object_ptr<Ui::SlideWrap<Ui::VerticalLayout>>(
		parent,
		object_ptr<Ui::VerticalLayout>(parent));
	const auto raw = wrap.data();
	const auto inner = raw->entity();
	const auto button = inner->add(
		object_ptr<Ui::RoundButton>(
			inner,
			tr::lng_agent_add_key(),
			st::infoOpenApp),
		st::infoOpenAppMargin,
		style::al_justify);
	button->setFullRadius(true);

	const auto window = controller->parentController();
	button->setClickedCallback([=] {
		window->show(Box(AgentConnectBox, window, bot));
	});

	raw->setDuration(st::infoSlideDuration)->toggleOn(AddKeyShownValue(bot));

	// Layout insertion shows even wrappers whose initial toggle is off.
	raw->shownValue(
	) | rpl::filter([=](bool shown) {
		return shown && !raw->toggled();
	}) | rpl::on_next([=] {
		raw->finishAnimating();
	}, raw->lifetime());

	const auto agent = &bot->session().api().agentProviders();
	agent->isAgentBotValue(
		bot
	) | rpl::filter(rpl::mappers::_1) | rpl::on_next([=] {
		agent->requestSettings();
	}, raw->lifetime());

	blocks.add(Ui::VerticalBlocks::Part{
		.widget = std::move(wrap),
		.shown = raw->toggledValue(),
	});
	blocks.addAbout({
		.text = tr::lng_agent_add_key_about(tr::marked),
		.shown = raw->toggledValue(),
	});
}

} // namespace Info::Profile
