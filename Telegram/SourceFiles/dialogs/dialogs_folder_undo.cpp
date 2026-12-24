/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "dialogs/dialogs_folder_undo.h"

#include "api/api_chat_filters_remove_manager.h"
#include "data/data_chat_filters.h"
#include "data/data_session.h"
#include "history/history.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "window/window_undo_toast.h"

namespace Dialogs {

void RemoveFolderWithUndo(
		not_null<Main::Session*> session,
		FilterId id,
		std::vector<not_null<PeerData*>> leave) {
	const auto filters = &session->data().chatsFilters();
	const auto &list = filters->list();
	const auto i = ranges::find(list, id, &Data::ChatFilter::id);
	if (!id || i == end(list)) {
		return;
	}
	if (!i->chatlist()) {
		filters->remove(id);
		Api::RemoveChatFilter(session, id, {}, nullptr, nullptr);
		return;
	}
	const auto index = int(i - begin(list));
	const auto title = i->titleText().text;
	const auto removed = filters->removeTemporarily(id);
	auto hidden = std::vector<not_null<History*>>();
	for (const auto &peer : leave) {
		const auto history = session->data().historyLoaded(peer);
		if (history && !history->pendingRemoval()) {
			history->setPendingRemoval(true);
			hidden.push_back(history);
		}
	}
	const auto reveal = [=] {
		for (const auto &history : hidden) {
			history->setPendingRemoval(false);
		}
	};
	const auto restore = [=] {
		reveal();
		filters->finishRemoval(removed, index);
	};
	const auto done = [=] {
		reveal();
		filters->finishRemoval(removed);
	};
	auto action = Window::UndoAction{
		.text = tr::lng_undo_folder_removed(
			tr::now,
			lt_folder,
			tr::bold(title),
			tr::marked),
		.commit = [=] {
			if (removed.expired()) {
				reveal();
				return;
			}
			Api::RemoveChatFilter(session, id, leave, done, restore);
		},
		.undo = restore,
	};
	Window::ShowUndoToast(session, std::move(action));
}

} // namespace Dialogs
