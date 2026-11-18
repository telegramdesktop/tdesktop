/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "secret_chats/secret_chats_chat_window.h"

#include "data/data_secret_chat.h"
#include "data/data_session.h"
#include "history/view/history_view_element.h"
#include "history/history.h"
#include "history/history_item.h"
#include "main/main_session.h"
#include "secret_chats/secret_chats_chat.h"

namespace SecretChats {

void Chat::materializeStartupItems() {
	if (_history.empty()) {
		return;
	}
	ensurePreviewMaterialized();
	applyHistoryCounts();
}

bool Chat::arrivalWindowed() const {
	return !_fullyMaterialized
		|| int(_history.size()) > kFullMaterializeLimit;
}

void Chat::materializeFullHistory() {
	ensurePayloads(0, int(_history.size()) - 1);
	for (const auto &record : _history) {
		materializeRecord(record);
	}
	applyHistoryCounts();
	_fullyMaterialized = true;
	if (!_history.empty()) {
		_windowLo = 0;
		_windowHi = int(_history.size()) - 1;
	}
}

void Chat::ensurePreviewMaterialized() {
	if (_fullyMaterialized || _history.empty()) {
		return;
	}
	const auto &last = _history.back();
	if (!session().data().message(_peer->id, MsgId(last.msgId))) {
		materializeRecord(last);
		applyHistoryCounts();
	}
}

void Chat::ensureFullyMaterialized() {
	if (_fullyMaterialized) {
		return;
	}
	dematerializeHistory();
	materializeFullHistory();
}

void Chat::dematerializeHistory() {
	const auto history = session().data().historyLoaded(_peer);
	if (!history) {
		return;
	}
	auto items = std::vector<not_null<HistoryItem*>>();
	for (const auto &block : history->blocks) {
		for (const auto &view : block->messages) {
			items.push_back(view->data());
		}
	}
	_dematerializing = true;
	for (const auto item : items) {
		item->destroy();
	}
	_dematerializing = false;
	_windowLo = _windowHi = -1;
}

constexpr auto kMaterializedWindowCap = 400;
constexpr auto kMaterializedSuffixCap = 100;
constexpr auto kSequentialExtension = 100;

void Chat::updateWindow(int from, int till) {
	_windowLo = from;
	_windowHi = till;
	if (from >= 0) {
		unloadPayloadOutside(from, till);
	}
}

void Chat::buildWindow(int from, int till) {
	dematerializeHistory();
	ensurePayloads(from, till);
	for (auto i = from; i <= till; ++i) {
		materializeRecord(_history[i]);
	}
	updateWindow(from, till);
}

void Chat::rematerializeSuffix(int suffix) {
	const auto total = int(_history.size());
	ensurePayloads(suffix, total - 1);
	for (auto i = suffix; i < total; ++i) {
		materializeRecord(_history[i]);
	}
}

bool Chat::itemExistsAt(int index) const {
	return session().data().message(
		_peer->id,
		MsgId(_history[index].msgId)) != nullptr;
}

int Chat::materializedSuffixLo() const {
	auto i = int(_history.size()) - 1;
	while (i >= 0 && itemExistsAt(i)) {
		--i;
	}
	return i + 1;
}

int Chat::recordIndexByMsgId(MsgId around) const {
	const auto total = int(_history.size());
	if (total <= 0 || around <= 0) {
		return 0;
	}
	const auto i = ranges::lower_bound(
		_history,
		around.bare,
		ranges::less(),
		&HistoryRecord::msgId);
	return (i == end(_history)) ? (total - 1) : int(i - begin(_history));
}

MsgId Chat::firstUnreadMsgId() const {
	for (const auto &record : _history) {
		if (record.unread) {
			return MsgId(record.msgId);
		}
	}
	return MsgId(0);
}

void Chat::materializeArrived(int index) {
	materializeNewRecord(_history[index]);
	registerArrivedIndex(index);
}

void Chat::registerArrivedIndex(int index) {
	if (_fullyMaterialized) {
		_fullyMaterialized = false;
		_windowLo = _windowHi = -1;
	}
	if ((_windowHi >= 0) && (index == _windowHi + 1)) {
		_windowHi = index;
		const auto newLo = std::max(
			_windowLo,
			_windowHi
				- kMaterializedWindowCap
				- kMaterializedSuffixCap
				+ 1);
		destroyRange(_windowLo, newLo);
		_windowLo = newLo;
	} else {
		trimMaterializedSuffix();
	}
}

void Chat::trimMaterializedSuffix() {
	const auto total = int(_history.size());
	auto suffix = materializedSuffixLo();
	const auto wasDematerializing = _dematerializing;
	_dematerializing = true;
	while (total - suffix > kMaterializedSuffixCap) {
		if (const auto item = session().data().message(
				_peer->id,
				MsgId(_history[suffix].msgId))) {
			item->destroy();
		}
		++suffix;
	}
	_dematerializing = wasDematerializing;
}

void Chat::destroyRange(int from, int tillExclusive) {
	const auto wasDematerializing = _dematerializing;
	_dematerializing = true;
	for (auto i = from; i < tillExclusive; ++i) {
		if (const auto item = session().data().message(
				_peer->id,
				MsgId(_history[i].msgId))) {
			item->destroy();
		}
	}
	_dematerializing = wasDematerializing;
}

void Chat::materializeAround(MsgId around, int before, int after) {
	if (session().data().itemNotificationDispatching()) {
		return;
	}
	ensureSearchSlots();
	if (_materializing) {
		return;
	}
	_materializing = true;
	const auto guard = gsl::finally([&] { _materializing = false; });
	const auto unreadGuard = gsl::finally([&] {
		history()->setUnreadCountSuppressed(false);
		applyHistoryCounts();
	});
	history()->setUnreadCountSuppressed(true);
	const auto total = int(_history.size());
	if (total > kFullMaterializeLimit) {
		_fullyMaterialized = false;
	}
	if (total <= kFullMaterializeLimit) {
		ensureFullyMaterialized();
		return;
	}
	const auto idx = recordIndexByMsgId(around);
	auto from = std::clamp(idx - before, 0, total - 1);
	auto till = std::clamp(idx + after, 0, total - 1);
	const auto sameGroup = [&](int a, int b) {
		const auto grouped = _history[a].groupedId;
		return grouped && (grouped == _history[b].groupedId);
	};
	while (from > 0 && sameGroup(from - 1, from)) {
		--from;
	}
	while (till + 1 < total && sameGroup(till, till + 1)) {
		++till;
	}
	if (till - from + 1 > kMaterializedWindowCap) {
		if (idx - from >= till - idx) {
			from = std::max(
				from,
				idx - kMaterializedWindowCap + 1);
			till = from + kMaterializedWindowCap - 1;
		} else {
			till = std::min(
				till,
				idx + kMaterializedWindowCap - 1);
			from = till - kMaterializedWindowCap + 1;
		}
	}
	if (_windowLo >= 0 && from >= _windowLo && till <= _windowHi) {
		return;
	}
	const auto suffix = materializedSuffixLo();
	const auto buildFresh = [&](int lo, int hi) {
		buildWindow(lo, hi);
		if (_fullyMaterialized) {
			return;
		}
		const auto keepSuffix = (suffix < total)
			? std::max(suffix, total - kMaterializedSuffixCap)
			: total;
		auto tail = std::max(hi + 1, keepSuffix);
		if (tail == total && hi + 1 < total) {
			// Keep at least the dialogs-row preview alive.
			tail = total - 1;
		}
		if (tail < total) {
			rematerializeSuffix(tail);
		}
	};
	if ((_windowLo >= 0)
		&& _windowHi == total - 1
		&& suffix == _windowLo
		&& from < _windowLo
		&& (_windowLo - from <= kSequentialExtension)
		&& till < _windowHi) {
		if (_windowHi - from + 1
			<= kMaterializedWindowCap + kMaterializedSuffixCap) {
			materializeOlderRange(from, _windowLo);
			_windowLo = from;
			refreshWindowReplies();
			return;
		}
		const auto newHi = from + kMaterializedWindowCap - 1;
		materializeOlderRange(from, _windowLo);
		destroyRange(newHi + 1, total - kMaterializedSuffixCap);
		updateWindow(from, newHi);
		refreshWindowReplies();
		return;
	}
	const auto tailExists = (suffix < total) && itemExistsAt(suffix);
	if (tailExists && (till >= suffix) && (_windowLo >= 0)) {
		const auto budget = kMaterializedWindowCap
			+ kMaterializedSuffixCap;
		if (_windowHi < suffix && from < suffix) {
			if (from >= total - budget) {
				const auto keepFrom = std::min(
					std::max(from, total - budget),
					suffix);
				destroyRange(_windowLo, _windowHi + 1);
				auto items
					= std::vector<
						not_null<
						HistoryItem*>>();
				items.reserve(suffix - keepFrom);
				for (auto i = keepFrom; i < suffix; ++i) {
					if (itemExistsAt(i)) {
						continue;
					}
					const auto item
						= createMaterializedItem(
							_history[i]);
					if (item) {
						items.emplace_back(item);
					}
				}
				if (!items.empty()) {
					history()->addCreatedLocalSliceBefore(
						MsgId(_history[suffix].msgId),
						items);
				}
				updateWindow(keepFrom, total - 1);
				refreshWindowReplies();
				return;
			}
		} else if (_windowHi >= suffix) {
			auto olderReady = (from >= _windowLo);
			if (!olderReady
				&& (from
					+ kMaterializedWindowCap
					- 1 >= _windowLo)) {
				materializeOlderRange(from, _windowLo);
				_windowLo = from;
				olderReady = true;
			}
			if (olderReady && (from <= _windowHi)) {
				const auto newLo = std::max(
					_windowLo,
					total - budget);
				destroyRange(_windowLo, newLo);
				updateWindow(newLo, total - 1);
				refreshWindowReplies();
				return;
			}
		}
	}
	if (till >= suffix) {
		const auto overlap = (_windowLo >= 0)
			&& (from <= _windowHi + 1)
			&& (till >= _windowLo);
		auto lo = overlap ? std::min(from, _windowLo) : from;
		lo = std::max(lo, total - kMaterializedWindowCap + 1);
		lo = std::min(lo, idx);
		buildWindow(lo, total - 1);
		return;
	}
	const auto windowValid = (_windowLo >= 0);
	if (!windowValid) {
		buildFresh(from, till);
		return;
	}
	const auto downNeeded = (from < _windowLo);
	const auto upNeeded = (till > _windowHi);
	if (downNeeded
		&& (till <= _windowHi)
		&& (from + kMaterializedWindowCap - 1 >= _windowLo)
		&& (_windowHi < suffix)) {
		const auto newHi = std::min(
			_windowHi,
			from + kMaterializedWindowCap - 1);
		materializeOlderRange(from, _windowLo);
		destroyRange(newHi + 1, _windowHi + 1);
		updateWindow(from, newHi);
		refreshWindowReplies();
		return;
	}
	if (!downNeeded
		&& upNeeded
		&& (from <= _windowHi + 1)
		&& (till - _windowHi <= kSequentialExtension)) {
		const auto newLo = std::max(
			_windowLo,
			till - kMaterializedWindowCap + 1);
		Assert((suffix >= total) || itemExistsAt(suffix));
		if ((suffix < total) && itemExistsAt(suffix)) {
			auto items = std::vector<not_null<HistoryItem*>>();
			items.reserve(till - _windowHi);
			for (auto i = _windowHi + 1; i <= till; ++i) {
				Assert(!itemExistsAt(i));
				if (const auto item = createMaterializedItem(
					_history[i])) {
					items.push_back(
						not_null<HistoryItem*>(
						item));
				}
			}
			history()->addCreatedLocalSliceBefore(
				MsgId(_history[suffix].msgId),
				items);
			if (till + 1 >= suffix) {
				const auto mergedLo = std::max(
					_windowLo,
					total
						- kMaterializedWindowCap
						- kMaterializedSuffixCap);
				destroyRange(_windowLo, mergedLo);
				updateWindow(mergedLo, total - 1);
			} else {
				destroyRange(_windowLo, newLo);
				updateWindow(newLo, till);
			}
		} else {
			for (auto i = _windowHi + 1; i <= till; ++i) {
				materializeRecord(_history[i]);
			}
			destroyRange(_windowLo, newLo);
			updateWindow(newLo, till);
		}
		refreshWindowReplies();
		return;
	}
	buildFresh(from, till);
}

} // namespace SecretChats
