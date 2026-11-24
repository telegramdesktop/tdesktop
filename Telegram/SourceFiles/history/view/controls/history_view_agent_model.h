/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

class PeerData;

namespace Api {
enum class AgentEffort : uchar;
} // namespace Api

namespace HistoryView::Controls {

struct AgentModelLabel {
	QString name;
	QString effort;

	friend inline bool operator==(
		const AgentModelLabel &,
		const AgentModelLabel &) = default;
};

struct AgentChatState {
	AgentModelLabel model;
	bool connected = false;
	bool active = false;

	friend inline bool operator==(
		const AgentChatState &,
		const AgentChatState &) = default;
};

[[nodiscard]] AgentChatState LookupAgentChatState(not_null<PeerData*> peer);
[[nodiscard]] rpl::producer<AgentChatState> AgentChatStateValue(
	not_null<PeerData*> peer);
[[nodiscard]] QString AgentModelStatusText(const AgentModelLabel &label);
[[nodiscard]] QString AgentEffortText(Api::AgentEffort effort);

} // namespace HistoryView::Controls
