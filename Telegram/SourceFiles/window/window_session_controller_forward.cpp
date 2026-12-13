/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "window/window_session_controller_forward.h"

#include "apiwrap.h"
#include "data/data_peer.h"
#include "data/data_session.h"
#include "data/data_thread.h"
#include "history/history.h"
#include "history/history_item.h"
#include "lang/lang_keys.h"
#include "main/main_account.h"
#include "main/main_domain.h"
#include "main/main_session.h"
#include "mainwidget.h"
#include "window/window_session_controller.h"

namespace Window {

DroppedPost TakeDroppedPost(
		not_null<Main::Session*> session,
		not_null<const QMimeData*> data) {
	for (const auto &[index, account] : session->domain().accounts()) {
		const auto source = account->maybeSession();
		if (!source
			|| source == session
			|| source->isTestMode() != session->isTestMode()) {
			continue;
		}
		const auto ids = source->data().takeMimeForwardIds(data);
		if (ids.empty()) {
			continue;
		} else if (ids.size() != 1 || !IsServerMsgId(ids.front().msg)) {
			return {};
		}
		const auto item = source->data().message(ids.front());
		if (!item || !item->allowsForward()) {
			return {};
		}
		const auto peer = item->history()->peer;
		if (!peer->isBroadcast() || peer->username().isEmpty()) {
			return {};
		}
		return { item->fullId(), peer->username() };
	}
	return {};
}

bool SessionNavigation::forwardDroppedPost(
		not_null<Data::Thread*> thread,
		not_null<const QMimeData*> data) {
	const auto post = TakeDroppedPost(_session, data);
	if (post.username.isEmpty()) {
		showToast(tr::lng_forward_cant(tr::now));
		return false;
	}

	const auto id = post.id;
	const auto target = base::make_weak(thread);
	const auto apply = crl::guard(this, [=] {
		if (!target) {
			return;
		}
		const auto post = _session->data().message(id);
		if (!post || !post->allowsForward()) {
			showToast(tr::lng_forward_cant(tr::now));
			return;
		}
		parentController()->content()->setForwardDraft(
			target.get(),
			Data::ForwardDraft{ .ids = { id } });
	});
	const auto resolved = [=](not_null<PeerData*> channel) {
		if (channel->id != id.peer || !channel->isBroadcast()) {
			showToast(tr::lng_forward_cant(tr::now));
		} else if (_session->data().message(id)) {
			apply();
		} else {
			_session->api().requestMessageData(channel, id.msg, apply);
		}
	};
	if (const auto channel = _session->data().peerLoaded(id.peer)
		; channel && channel->username() == post.username) {
		resolved(channel);
	} else {
		resolveUsername(post.username, resolved);
	}
	return true;
}

} // namespace Window
