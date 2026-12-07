/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/history.h"

#include "data/data_changes.h"
#include "data/data_history_messages.h"
#include "data/data_session.h"
#include "history/history_item.h"
#include "history/view/history_view_element.h"
#include "main/main_session.h"

void History::reinitLastKeyboard() {
	auto ids = base::flat_set<MsgId>();
	if (const auto messages = _messages.get()) {
		ids = messages->snapshot({
			MsgId(ServerMaxMsgId - 1),
			std::numeric_limits<int>::max(),
			0,
		}).messageIds;
	}
	if (loadedAtBottom()) {
		auto loaded = std::vector<MsgId>();
		for (const auto &block : blocks) {
			for (const auto &message : block->messages) {
				loaded.push_back(message->data()->id);
			}
		}
		ids.merge(loaded.begin(), loaded.end());
	}
	initLastKeyboard(ranges::views::all(
		ids
	) | ranges::views::transform([&](MsgId id) {
		return FullMsgId(peer->id, id);
	}) | ranges::to_vector);
}

void History::initLastKeyboard(
		const std::vector<FullMsgId> &ids,
		bool clearOnMiss) {
	auto senders = base::flat_set<not_null<PeerData*>>();
	const auto markupSenders = (peer->isChat() || peer->isMegagroup())
		? &senders
		: nullptr;
	lastKeyboardInited = false;
	for (const auto &id : ranges::views::reverse(ids)) {
		if (id.peer != peer->id) {
			continue;
		} else if (const auto item = owner().message(id)) {
			applyLoadedReplyKeyboard(item, markupSenders);
			if (lastKeyboardInited) {
				if (lastKeyboardId) {
					session().changes().historyUpdated(
						this,
						Data::HistoryUpdate::Flag::BotKeyboard);
				}
				return;
			}
		}
	}
	if (clearOnMiss) {
		clearLastKeyboard();
	}
}
