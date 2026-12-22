/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/history_view_unpin.h"

#include "apiwrap.h"
#include "data/data_changes.h"
#include "data/data_histories.h"
#include "data/data_saved_sublist.h"
#include "data/data_session.h"
#include "history/history.h"
#include "history/history_item.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "main/main_session_settings.h"
#include "window/window_undo_toast.h"

namespace HistoryView {
namespace {

void SendUnpin(
		not_null<Main::Session*> session,
		const std::shared_ptr<MessageIdsList> &ids,
		int index) {
	const auto pending = &session->data().histories().pendingMessages();
	while (index < ids->size()) {
		const auto id = (*ids)[index++];
		if (!pending->unpinning(id, ids)) {
			continue;
		}
		const auto item = session->data().message(id);
		if (!item || !item->canPin()) {
			pending->restorePin(&session->data(), id, ids);
			continue;
		}
		auto request = MTPmessages_UpdatePinnedMessage(
			MTP_flags(MTPmessages_UpdatePinnedMessage::Flag::f_unpin),
			item->history()->peer->input(),
			MTP_int(id.msg));
		session->api().request(
			std::move(request)
		).done([=](const MTPUpdates &result) {
			if (pending->unpinning(id, ids)) {
				pending->forgetUnpin(id);
			}
			session->api().applyUpdates(result);
			SendUnpin(session, ids, index);
		}).fail([=] {
			pending->restorePin(&session->data(), id, ids);
			SendUnpin(session, ids, index);
		}).send();
		return;
	}
}

void SendUnpinAll(not_null<Data::Thread*> thread) {
	const auto weak = base::make_weak(thread);
	const auto history = thread->owningHistory();
	const auto topicRootId = thread->topicRootId();
	const auto sublist = thread->asSublist();
	const auto monoforumPeerId = thread->monoforumPeerId();
	const auto api = &history->session().api();
	using Flag = MTPmessages_UnpinAllMessages::Flag;
	auto request = MTPmessages_UnpinAllMessages(
		MTP_flags((topicRootId ? Flag::f_top_msg_id : Flag())
			| (sublist ? Flag::f_saved_peer_id : Flag())),
		history->peer->input(),
		MTP_int(topicRootId.bare),
		sublist ? sublist->sublistPeer()->input() : MTPInputPeer());
	api->request(
		std::move(request)
	).done([=](const MTPmessages_AffectedHistory &result) {
		const auto offset = api->applyAffectedHistory(history->peer, result);
		if (const auto strong = weak.get()) {
			if (offset > 0) {
				SendUnpinAll(strong);
			} else {
				history->unpinMessagesFor(topicRootId, monoforumPeerId);
				strong->setUnpinningAll(false);
			}
		}
	}).fail([=] {
		if (const auto strong = weak.get()) {
			strong->setUnpinningAll(false);
		}
	}).send();
}

} // namespace

void UnpinWithUndo(
		not_null<Main::Session*> session,
		const MessageIdsList &ids) {
	const auto selected = std::make_shared<MessageIdsList>();
	const auto pending = &session->data().histories().pendingMessages();
	for (const auto &id : ids) {
		const auto item = session->data().message(id);
		if (item && item->isPinned() && item->canPin()) {
			selected->push_back(id);
			pending->unpin(item, selected);
		}
	}
	if (selected->empty()) {
		return;
	}
	const auto count = int(selected->size());
	const auto peer = session->data().peer(selected->front().peer);
	auto action = Window::UndoAction{
		.text = (count == 1)
			? tr::lng_undo_unpinned(tr::now, tr::marked)
			: tr::lng_undo_unpinned_many(
				tr::now,
				lt_count,
				count,
				tr::marked),
		.commit = [=] { SendUnpin(session, selected, 0); },
		.undo = [=] {
			for (const auto &id : *selected) {
				pending->restorePin(&session->data(), id, selected);
			}
		},
		.chat = peer->migrateToOrMe(),
		.iconLottie = u"toast/unpin"_q,
	};
	Window::ShowUndoToast(session, std::move(action));
}

void UnpinAllWithUndo(not_null<Data::Thread*> thread) {
	if (thread->unpinningAll()) {
		return;
	}
	thread->setUnpinningAll(true);
	const auto weak = base::make_weak(thread);
	auto action = Window::UndoAction{
		.text = tr::lng_undo_unpinned_all(tr::now, tr::marked),
		.commit = [=] {
			if (const auto strong = weak.get()) {
				SendUnpinAll(strong);
			}
		},
		.undo = [=] {
			if (const auto strong = weak.get()) {
				strong->setUnpinningAll(false);
			}
		},
		.chat = thread->peer(),
		.iconLottie = u"toast/unpin"_q,
	};
	Window::ShowUndoToast(&thread->session(), std::move(action));
}

void HidePinnedWithUndo(
		not_null<PeerData*> peer,
		MsgId topicRootId,
		PeerId monoforumPeerId,
		MsgId hiddenId,
		Fn<void()> onHidden) {
	const auto session = &peer->session();
	const auto read = [=] {
		return session->settings().hiddenPinnedMessageId(
			peer->id,
			topicRootId,
			monoforumPeerId);
	};
	const auto previous = read();
	const auto set = [=](MsgId id) {
		session->settings().setHiddenPinnedMessageId(
			peer->id,
			topicRootId,
			monoforumPeerId,
			id);
		session->saveSettingsDelayed();
		if (const auto history = peer->owner().historyLoaded(peer)) {
			if (const auto thread = history->threadFor(
					topicRootId,
					monoforumPeerId)) {
				session->changes().entryUpdated(
					thread,
					Data::EntryUpdate::Flag::HasPinnedMessages);
			}
		}
	};
	set(hiddenId);
	if (onHidden) {
		onHidden();
	}
	auto action = Window::UndoAction{
		.text = tr::lng_undo_pinned_hidden(tr::now, tr::marked),
		.undo = [=] {
			if (read() == hiddenId) {
				set(previous);
			}
		},
		.chat = peer,
		.iconLottie = u"toast/unpin"_q,
	};
	Window::ShowUndoToast(session, std::move(action));
}

} // namespace HistoryView
