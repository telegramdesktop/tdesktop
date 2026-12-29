/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/history_undo.h"

#include "apiwrap.h"
#include "base/unixtime.h"
#include "data/data_histories.h"
#include "data/data_peer.h"
#include "data/data_session.h"
#include "history/history.h"
#include "history/history_item.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "window/window_undo_toast.h"

namespace HistoryView {
namespace {

using Removal = Data::PendingMessageRemoval;

void Schedule(
		std::vector<Removal> removals,
		const QString &text,
		Fn<void()> commit,
		QWidget *source = nullptr) {
	Expects(!removals.empty());

	const auto session = &removals.front().history->session();
	const auto pending = &session->data().histories().pendingMessages();
	const auto chat = (removals.size() == 1)
		? removals.front().history->peer.get()
		: nullptr;
	const auto batch = pending->add(std::move(removals));
	session->data().sendHistoryChangeNotifications();

	const auto restore = [=] {
		pending->remove(batch);
		session->data().sendHistoryChangeNotifications();
	};
	auto action = Window::UndoAction{
		.text = tr::marked(text),
		.commit = [=] {
			commit();
			restore();
		},
		.undo = restore,
		.chat = chat,
	};
	Window::ShowUndoToast(session, std::move(action), source);
}

} // namespace

void ClearWithUndo(
		std::vector<not_null<History*>> histories,
		bool revoke) {
	auto removals = std::vector<Removal>();
	for (const auto &history : histories) {
		removals.push_back({ history });
	}
	const auto text = (histories.size() == 1)
		? tr::lng_undo_history_cleared(tr::now)
		: tr::lng_undo_histories_cleared(tr::now, lt_count, histories.size());
	const auto clear = [=] {
		for (const auto &history : histories) {
			const auto peer = history->peer;
			const auto both = revoke
				&& (histories.size() == 1
					|| (peer->isUser() && peer->canRevokeFullHistory()));
			history->session().api().clearHistory(peer, both);
		}
	};
	Schedule(std::move(removals), text, clear);
}

void DeleteByDatesWithUndo(
		not_null<History*> history,
		QDate firstDay,
		QDate lastDay,
		bool revoke) {
	const auto first = base::unixtime::serialize({ firstDay, QTime(0, 0) });
	const auto last = base::unixtime::serialize(
		{ lastDay, QTime(23, 59, 59) });
	const auto from = first - 1;
	const auto till = last + 1;
	const auto text = tr::lng_undo_dates_deleted(
		tr::now,
		lt_count,
		firstDay.daysTo(lastDay) + 1);
	const auto remove = [=] {
		history->owner().histories().deleteMessagesByDates(
			history,
			from,
			till,
			revoke);
	};
	Schedule({ { history, {}, from, till } }, text, remove);
}

void DeleteMessagesWithUndo(
		not_null<Main::Session*> session,
		const MessageIdsList &ids,
		bool revoke,
		QWidget *source) {
	const auto perform = [=](const MessageIdsList &items) {
		session->data().histories().deleteMessages(items, revoke);
		session->data().sendHistoryChangeNotifications();
	};
	if (revoke) {
		perform(ids);
		return;
	}
	const auto &pending = session->data().histories().pendingMessages();
	auto removals = std::vector<Removal>();
	auto selected = MessageIdsList();
	for (const auto &id : ids) {
		const auto item = session->data().message(id);
		if (!item) {
			continue;
		} else if (!item->isRegular()
			|| item->isScheduled()
			|| item->history()->peer->isChannel()
			|| item->history()->peer->isSelf()
			|| item->isSavedMusicItem()
			|| item->isEphemeral()) {
			perform(ids);
			return;
		} else if (pending.hidden(item)) {
			continue;
		}
		const auto history = item->history();
		const auto i = ranges::find(removals, history, &Removal::history);
		if (i == end(removals)) {
			removals.push_back({ history, { id.msg } });
		} else if (!i->ids.emplace(id.msg).second) {
			continue;
		}
		selected.push_back(id);
	}
	if (removals.empty()) {
		return;
	}
	const auto text = tr::lng_undo_messages_deleted(
		tr::now,
		lt_count,
		selected.size());
	const auto remove = [=] { perform(selected); };
	Schedule(std::move(removals), text, remove, source);
}

} // namespace HistoryView
