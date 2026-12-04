/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/history.h"

#include "data/data_history_messages.h"
#include "data/data_session.h"
#include "history/history_item.h"
#include "history/view/history_view_element.h"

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
	auto senders = base::flat_set<not_null<PeerData*>>();
	const auto markupSenders = (peer->isChat() || peer->isMegagroup())
		? &senders
		: nullptr;
	lastKeyboardInited = false;
	for (auto i = ids.rbegin(); i != ids.rend(); ++i) {
		if (const auto item = owner().message(peer->id, *i)) {
			applyLoadedReplyKeyboard(item, markupSenders);
			if (lastKeyboardInited) {
				return;
			}
		}
	}
	clearLastKeyboard();
}
