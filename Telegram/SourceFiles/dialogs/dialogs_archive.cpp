/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "dialogs/dialogs_archive.h"

#include "apiwrap.h"
#include "chat_helpers/compose/compose_show.h"
#include "data/data_folder.h"
#include "data/data_session.h"
#include "history/history.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "main/main_session_settings.h"
#include "storage/storage_account.h"
#include "ui/toast/toast.h"
#include "window/window_undo_toast.h"

#include "styles/style_chat_helpers.h"
#include "styles/style_window.h"

namespace Dialogs {
namespace {

constexpr auto kArchiveHintShown = "archive_hint_shown"_cs;
constexpr auto kHintDuration = crl::time(5000);

void RestorePins(
		not_null<Main::Session*> session,
		const std::vector<not_null<History*>> &histories,
		const std::vector<Key> &order) {
	auto &data = session->data();
	auto changed = false;
	const auto &current = data.pinnedChatsOrder(nullptr);
	for (auto i = 0; i != order.size(); ++i) {
		const auto key = order[i];
		const auto history = key.history();
		if (!history
			|| !ranges::contains(histories, not_null<History*>(history))
			|| history->folder()
			|| !history->inChatList()
			|| history->isPinnedDialog(0)
			|| current.size() >= data.pinnedChatsLimit(nullptr)) {
			continue;
		}
		data.setChatPinned(key, 0, true);
		for (auto j = 1; j <= i && j < current.size(); ++j) {
			data.reorderTwoPinnedChats(0, key, current[j]);
		}
		changed = true;
	}
	if (changed) {
		session->api().savePinnedOrder(nullptr);
	}
}

} // namespace

void ArchiveChats(
		std::shared_ptr<ChatHelpers::Show> show,
		const std::vector<not_null<History*>> &histories) {
	if (histories.empty()) {
		return;
	}
	const auto session = &histories.front()->session();
	const auto folder = session->data().folder(Data::Folder::kId);
	const auto hint = folder->chatsList()->empty()
		&& !session->settings().archiveInMainMenu()
		&& !session->local().readPref<bool>(kArchiveHintShown);
	const auto order = session->data().pinnedChatsOrder(nullptr);
	session->api().toggleHistoriesArchived(histories, true);
	for (const auto &history : histories) {
		history->setFolder(folder);
	}

	const auto icon = u"toast/chats_archived"_q;
	if (hint) {
		session->local().writePref<bool>(kArchiveHintShown, true);
		show->showToast({
			.text = tr::lng_archived_added(tr::now, tr::marked),
			.iconLottie = icon,
			.iconLottieSize = st::toastLottieIconSize,
			.st = &st::windowArchiveToast,
			.duration = kHintDuration,
		});
		return;
	}
	const auto undo = [=] {
		auto restore = std::vector<not_null<History*>>();
		for (const auto &history : histories) {
			if (history->folder() == folder && history->inChatList()) {
				restore.push_back(history);
			}
		}
		const auto done = [=] { RestorePins(session, restore, order); };
		session->api().toggleHistoriesArchived(restore, false, done);
		for (const auto &history : restore) {
			history->clearFolder();
		}
	};
	auto action = Window::UndoAction{
		.text = (histories.size() == 1)
			? tr::lng_undo_archived(tr::now, tr::marked)
			: tr::lng_undo_archived_many(
				tr::now,
				lt_count,
				histories.size(),
				tr::marked),
		.undo = undo,
		.iconLottie = icon,
	};
	Window::ShowUndoToast(session, std::move(action));
}

} // namespace Dialogs
