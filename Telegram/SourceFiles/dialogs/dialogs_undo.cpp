/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "dialogs/dialogs_undo.h"

#include "apiwrap.h"
#include "core/application.h"
#include "data/data_session.h"
#include "history/history.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "window/window_undo_toast.h"

namespace Dialogs {
namespace {

[[nodiscard]] QString DeleteText(const std::vector<ChatToDelete> &chats) {
	if (chats.size() > 1) {
		return tr::lng_undo_chats_deleted(tr::now, lt_count, chats.size());
	}
	const auto &[peer, revoke] = chats.front();
	if (peer->isUser()) {
		return tr::lng_undo_chat_deleted(tr::now);
	} else if (peer->isBroadcast()) {
		return (revoke
			? tr::lng_undo_channel_deleted
			: tr::lng_undo_channel_left)(tr::now);
	}
	return (revoke
		? tr::lng_undo_group_deleted
		: tr::lng_undo_group_left)(tr::now);
}

} // namespace

void DeleteChatsWithUndo(
		std::vector<ChatToDelete> chats,
		Fn<void()> beforeDelete) {
	std::erase_if(chats, [](const ChatToDelete &chat) {
		return chat.peer->owner().history(chat.peer)->pendingRemoval();
	});
	if (chats.empty()) {
		return;
	}
	const auto session = &chats.front().peer->session();
	for (const auto &[peer, revoke] : chats) {
		Core::App().closeChatFromWindows(peer);
		session->data().history(peer)->setPendingRemoval(true);
	}
	auto action = Window::UndoAction{
		.text = DeleteText(chats),
		.commit = [=] {
			if (beforeDelete) {
				beforeDelete();
			}
			for (const auto &[peer, revoke] : chats) {
				session->api().deleteConversation(peer, revoke);
			}
		},
		.undo = [=] {
			for (const auto &[peer, revoke] : chats) {
				session->data().history(peer)->setPendingRemoval(false);
			}
		},
	};
	Window::ShowUndoToast(session, std::move(action));
}

} // namespace Dialogs
