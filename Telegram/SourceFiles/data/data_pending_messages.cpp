/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "data/data_pending_messages.h"

#include "data/data_groups.h"
#include "data/data_session.h"
#include "history/view/history_view_element.h"
#include "history/history.h"
#include "history/history_item.h"

namespace Data {

bool PendingMessageRemoval::full() const {
	return ids.empty() && !till;
}

bool PendingMessageRemoval::contains(MsgId id, TimeId date) const {
	return till
		? (date > from && date < till)
		: (ids.empty() || ids.contains(id));
}

PendingMessages::Batch PendingMessages::add(
		std::vector<PendingMessageRemoval> removals) {
	for (auto i = removals.size(); i != 0;) {
		const auto &entry = removals[--i];
		if (entry.full()) {
			if (const auto migrated = entry.history->migrateFrom()) {
				removals.push_back({ migrated });
			}
		}
	}
	const auto batch = std::make_shared<std::vector<PendingMessageRemoval>>(
		std::move(removals));
	_pending.push_back(batch);
	for (const auto &entry : *batch) {
		refresh(entry);
	}
	return batch;
}

void PendingMessages::remove(const Batch &batch) {
	const auto i = ranges::find(_pending, batch);
	if (i == end(_pending)) {
		return;
	}
	_pending.erase(i);
	for (const auto &entry : *batch) {
		refresh(entry);
	}
}

void PendingMessages::unpin(
		not_null<HistoryItem*> item,
		const std::shared_ptr<MessageIdsList> &selection) {
	const auto id = item->fullId();
	item->setIsPinned(false);
	_unpinned.emplace(id, selection);
}

bool PendingMessages::unpinning(
		FullMsgId id,
		const std::shared_ptr<MessageIdsList> &selection) const {
	const auto i = _unpinned.find(id);
	return (i != end(_unpinned)) && (i->second.lock() == selection);
}

void PendingMessages::forgetUnpin(FullMsgId id) {
	_unpinned.remove(id);
}

void PendingMessages::restorePin(
		not_null<Session*> owner,
		FullMsgId id,
		const std::shared_ptr<MessageIdsList> &selection) {
	if (!unpinning(id, selection)) {
		return;
	}
	forgetUnpin(id);
	if (const auto item = owner->message(id)) {
		item->setIsPinned(true);
	}
}

bool PendingMessages::hidden(not_null<const HistoryItem*> item) const {
	return item->isRegular()
		&& hidden(item->history(), item->id, item->date());
}

bool PendingMessages::hidden(
		not_null<const History*> history,
		MsgId id,
		TimeId date) const {
	if (!history->hasPendingMessageRemoval()) {
		return false;
	} else if (history->pendingClear()) {
		return true;
	}
	for (const auto &batch : _pending) {
		for (const auto &entry : *batch) {
			if (entry.history == history && entry.contains(id, date)) {
				return true;
			}
		}
	}
	return false;
}

rpl::producer<not_null<History*>> PendingMessages::changes() const {
	return _changes.events();
}

void PendingMessages::refresh(const PendingMessageRemoval &removal) {
	const auto history = removal.history;
	auto pending = false;
	auto cleared = false;
	for (const auto &batch : _pending) {
		const auto i = ranges::find(
			*batch,
			history,
			&PendingMessageRemoval::history);
		if (i != end(*batch)) {
			pending = true;
			cleared |= i->full();
		}
	}
	history->setPendingMessageRemoval(pending);
	history->setPendingClear(cleared);
	if (!removal.ids.empty()) {
		auto &groups = history->owner().groups();
		auto refreshed = base::flat_set<MessageGroupId>();
		for (const auto id : removal.ids) {
			const auto item = history->owner().message(history->peer, id);
			if (item
				&& groups.find(item)
				&& refreshed.emplace(item->groupId()).second) {
				groups.refreshMessage(item, true);
			}
		}
	}
	auto last = (HistoryView::Element*)nullptr;
	for (const auto &block : history->blocks) {
		for (const auto &view : block->messages) {
			view->setPendingResize();
			if (view->isHidden()) {
				view->setDisplayDate(false);
			} else {
				view->previousInBlocksChanged();
				if (!view->data()->isEmpty()) {
					last = view.get();
				}
			}
		}
	}
	if (last) {
		last->nextInBlocksRemoved();
	}
	history->owner().notifyHistoryChangeDelayed(history);
	_changes.fire_copy(history);
}

} // namespace Data
