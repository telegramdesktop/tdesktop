/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/controls/history_view_agent_model.h"

#include "api/api_agent_providers.h"
#include "apiwrap.h"
#include "data/data_peer.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"

namespace HistoryView::Controls {
namespace {

[[nodiscard]] AgentChatState BuildChatState(
		bool recognised,
		const Api::AgentSettings &settings) {
	const auto active = recognised && settings.loaded && !settings.noAccess;
	const auto connected = active
		&& !settings.keys.empty()
		&& !settings.activeProvider.isEmpty();
	if (!active || settings.model.isEmpty()) {
		return { .connected = connected, .active = active };
	}
	return {
		.model = {
			.name = (settings.modelName.isEmpty()
				? settings.model
				: settings.modelName),
			.effort = (settings.effortSupported
				? AgentEffortText(settings.effort)
				: QString()),
		},
		.connected = connected,
		.active = true,
	};
}

} // namespace

AgentChatState LookupAgentChatState(not_null<PeerData*> peer) {
	const auto agent = &peer->session().api().agentProviders();
	return BuildChatState(agent->isAgentBot(peer), agent->settings());
}

rpl::producer<AgentChatState> AgentChatStateValue(
		not_null<PeerData*> peer) {
	const auto agent = &peer->session().api().agentProviders();
	return rpl::combine(
		agent->isAgentBotValue(
			peer
		) | rpl::before_next([=](bool recognised) {
			if (recognised) {
				agent->requestSettings();
			}
		}),
		agent->settingsValue(),
		rpl::single(rpl::empty) | rpl::then(Lang::Updated())
	) | rpl::map([](
			bool recognised,
			const Api::AgentSettings &settings,
			rpl::empty_value) {
		return BuildChatState(recognised, settings);
	});
}

QString AgentModelStatusText(const AgentModelLabel &label) {
	if (label.name.isEmpty() || label.effort.isEmpty()) {
		return label.name;
	}
	return tr::lng_agent_model_status(
		tr::now,
		lt_model,
		label.name,
		lt_effort,
		label.effort);
}

QString AgentEffortText(Api::AgentEffort effort) {
	struct Phrase {
		Api::AgentEffort effort = Api::AgentEffort::Unknown;
		tr::phrase<> phrase;
	};
	static constexpr auto kPhrases = std::array{
		Phrase{ Api::AgentEffort::Fast, tr::lng_agent_effort_fast },
		Phrase{ Api::AgentEffort::Medium, tr::lng_agent_effort_medium },
		Phrase{ Api::AgentEffort::Expert, tr::lng_agent_effort_expert },
		Phrase{ Api::AgentEffort::Ultra, tr::lng_agent_effort_ultra },
	};
	for (const auto &entry : kPhrases) {
		if (entry.effort == effort) {
			return entry.phrase(tr::now);
		}
	}
	return QString();
}

} // namespace HistoryView::Controls
