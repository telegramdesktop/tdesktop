/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "dialogs/dialogs_undo.h"

#include "api/api_blocked_peers.h"
#include "api/api_delete_thread.h"
#include "apiwrap.h"
#include "chat_helpers/compose/compose_show.h"
#include "core/application.h"
#include "data/data_channel.h"
#include "data/data_chat.h"
#include "data/data_session.h"
#include "history/history.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "window/window_controller.h"
#include "window/window_separate_id.h"
#include "window/window_session_controller.h"
#include "window/window_undo_toast.h"

namespace Dialogs {
namespace {

[[nodiscard]] QString DeleteText(const std::vector<ChatToDelete> &chats) {
	if (chats.size() > 1) {
		return tr::lng_undo_chats_deleted(tr::now, lt_count, chats.size());
	}
	const auto &[peer, revoke, stopBot] = chats.front();
	const auto channel = peer->asChannel();
	if (peer->isOneOnOne()) {
		return tr::lng_undo_chat_deleted(tr::now);
	} else if (channel && channel->isCommunity()) {
		return tr::lng_undo_community_deleted(tr::now);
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
		Fn<void()> confirmed) {
	Expects(!confirmed || chats.size() == 1);

	std::erase_if(chats, [](const ChatToDelete &chat) {
		const auto channel = chat.peer->asChannel();
		return (!chat.revoke && channel && channel->isCommunity())
			|| chat.peer->owner().history(chat.peer)->pendingRemoval();
	});
	if (chats.empty()) {
		return;
	}
	const auto session = &chats.front().peer->session();
	for (const auto &[peer, revoke, stopBot] : chats) {
		Core::App().closeChatFromWindows(peer);
		session->data().history(peer)->setPendingRemoval(true);
	}
	auto action = Window::UndoAction{
		.text = tr::marked(DeleteText(chats)),
		.commit = [=] {
			for (const auto &[peer, revoke, stopBot] : chats) {
				const auto channel = peer->asChannel();
				const auto chat = peer->asChat();
				const auto allowed = channel
					? channel->canDelete()
					: !chat || chat->amCreator();
				if (revoke && !allowed) {
					session->data().history(peer)->setPendingRemoval(false);
				} else if (confirmed) {
					confirmed();
				} else {
					if (stopBot) {
						session->api().blockedPeers().block(peer);
					}
					session->api().deleteConversation(peer, revoke);
				}
			}
		},
		.undo = [=] {
			for (const auto &[peer, revoke, stopBot] : chats) {
				session->data().history(peer)->setPendingRemoval(false);
			}
		},
	};
	Window::ShowUndoToast(session, std::move(action));
}

void DeleteManagedChatWithUndo(
		std::shared_ptr<ChatHelpers::Show> show,
		not_null<PeerData*> peer) {
	Expects(peer->isChat() || peer->isChannel());

	const auto channel = peer->asChannel();
	const auto session = &peer->session();
	show->hideLayer();
	if (!channel) {
		DeleteChatsWithUndo({ { peer, true } });
		return;
	}
	const auto migrated = channel->migrateFrom();
	const auto remove = [=] {
		const auto finish = [=] {
			session->data().history(peer)->setPendingRemoval(false);
		};
		if (migrated) {
			session->api().deleteConversation(migrated, false);
		}
		auto request = MTPchannels_DeleteChannel(channel->inputChannel());
		session->api().request(
			std::move(request)
		).done([=](const MTPUpdates &result) {
			session->api().applyUpdates(result);
			finish();
		}).fail([=](const MTP::Error &error) {
			finish();
			if (error.type() != u"CHANNEL_NOT_MODIFIED"_q) {
				MTP::ShowErrorFallback(show, error);
			}
		}).send();
	};
	if (channel->isForum()) {
		Core::App().closeChatFromWindows(peer);
		remove();
	} else {
		DeleteChatsWithUndo({ { peer, true } }, remove);
	}
}

void DeleteThreadWithUndo(not_null<Data::Thread*> thread) {
	Expects(thread->asTopic() || thread->asSublist());

	if (thread->pendingRemoval()) {
		return;
	}
	const auto session = &thread->session();
	const auto weak = base::make_weak(thread);
	auto windows = std::vector<base::weak_ptr<Window::SessionController>>();
	for (const auto &window : session->windows()) {
		windows.push_back(base::make_weak(window));
	}
	for (const auto &window : windows) {
		if (!weak || !window) {
			continue;
		}
		if (window->windowId().thread == thread) {
			Core::App().closeWindow(&window->window());
		} else if (window->activeChatCurrent().thread() == thread) {
			window->showBackFromStack();
			if (weak
				&& window
				&& window->activeChatCurrent().thread() == thread) {
				window->showByInitialId();
			}
		}
	}
	if (!weak) {
		return;
	}
	thread->setPendingRemoval(true);
	auto action = Window::UndoAction{
		.text = (thread->asTopic()
			? tr::lng_undo_topic_deleted
			: tr::lng_undo_sublist_deleted)(tr::now, tr::marked),
		.commit = [=] {
			if (const auto strong = weak.get()) {
				Api::DeleteThread(strong);
			}
		},
		.undo = [=] {
			if (const auto strong = weak.get()) {
				strong->setPendingRemoval(false);
			}
		},
	};
	Window::ShowUndoToast(session, std::move(action));
}

} // namespace Dialogs
