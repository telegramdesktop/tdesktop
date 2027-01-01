/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "secret_chats/secret_chats_chat_window.h"

#include "base/flat_set.h"
#include "base/unixtime.h"
#include "data/data_secret_chat.h"
#include "data/data_session.h"
#include "history/view/history_view_element.h"
#include "history/history.h"
#include "history/history_item.h"
#include "history/history_item_components.h"
#include "main/main_session.h"
#include "secret_chats/secret_chats_chat.h"
#include "secret_chats/secret_chats_instance.h"
#include "secret_chats/secret_chats_lifetime.h"
#include "storage/storage_account.h"

namespace SecretChats {
namespace {

constexpr auto kMaterializedWindowCap = 400;
constexpr auto kMaterializedSuffixCap = 100;
constexpr auto kAlbumEdgeLimit = 10;

} // namespace

Task<> Chat::materializeStartupItems() {
	co_await ensurePreviewMaterialized();
	co_await applyHistoryCounts();
}

bool Chat::arrivalWindowed() const {
	return true;
}

Task<> Chat::ensurePreviewMaterialized() {
	if (_materializing) {
		co_return;
	}
	const auto tail = co_await queryHeads({
		.limit = 1,
		.newestFirst = true,
	});
	if (!tail || tail->empty()) {
		co_return;
	}
	const auto index = cacheHead(tail->front());
	if (_windowLo < 0) {
		_windowLo = _windowHi = index;
	}
	if (!itemExistsAt(index)) {
		co_await ensurePayloadAt(index);
		const auto &record = _history[index];
		_materializing = true;
		materializeRecord(record);
		_materializing = false;
	}
}

bool Chat::itemExistsAt(int index) const {
	return session().data().message(
		_peer->id,
		MsgId(_history[index].msgId)) != nullptr;
}

int Chat::recordIndexByMsgId(MsgId around) const {
	const auto i = ranges::lower_bound(
		_history,
		around.bare,
		ranges::less(),
		&HistoryRecord::msgId);
	return (i == end(_history))
		? std::max(int(_history.size()) - 1, 0)
		: int(i - begin(_history));
}

Task<Chat::WindowBounds> Chat::materializedWindow() const {
	if (_windowLo < 0 || _windowHi >= int(_history.size())) {
		co_return { -1, -1 };
	}
	auto &local = session().local();
	const auto from = co_await local.countSecretChatHeads(
		id(),
		{ .last = _history[_windowLo].msgId - 1 });
	const auto till = co_await local.countSecretChatHeads(
		id(),
		{ .last = _history[_windowHi].msgId - 1 });
	co_return (from && till) ? WindowBounds{ *from, *till }
		: WindowBounds{ -1, -1 };
}

Task<MsgId> Chat::firstUnreadMsgId() const {
	if (_state.inboxReadTillId == std::numeric_limits<int64>::max()) {
		co_return MsgId();
	}
	const auto first = co_await queryHeads({
		.filter = HeadFilter::Inbox,
		.first = _state.inboxReadTillId + 1,
		.limit = 1,
	});
	co_return (first && !first->empty())
		? MsgId(first->front().msgId)
		: MsgId();
}

void Chat::materializeArrived(int index) {
	materializeNewRecord(_history[index]);
	registerArrivedIndex(index);
}

void Chat::registerArrivedIndex(int index) {
	if (_materializing || _dematerializing) {
		return;
	}
	auto extended = false;
	if (_windowHi == index - 1
		&& _windowLo >= 0
		&& kMaterializedWindowCap > _windowHi - _windowLo + 1) {
		_windowHi = index;
		extended = true;
	}
	const auto windowMsgId = [this](int at) -> int64 {
		return (at >= 0 && int(_history.size()) > at)
			? _history[at].msgId
			: LLONG_MIN;
	};
	if (_evictValid && extended) {
		_evictWindowHiMsgId = windowMsgId(_windowHi);
	}
	const auto historySize = int(_history.size());
	const auto tail = historySize - kMaterializedSuffixCap;
	const auto boundMsgId = historySize == 0
		? LLONG_MAX
		: (tail >= 0 ? _history[tail].msgId : _history.front().msgId);
	const auto frontMsgId = historySize == 0
		? LLONG_MIN
		: _history.front().msgId;
	if (_evictValid
		&& (frontMsgId != _evictFrontMsgId
			|| windowMsgId(_windowLo) != _evictWindowLoMsgId
			|| windowMsgId(_windowHi) != _evictWindowHiMsgId)) {
		_evictValid = false;
	}
	const auto wasDematerializing = _dematerializing;
	_dematerializing = true;
	_replacingHistoryWindow = true;
	const auto evictAt = [this](int i) {
		if (const auto item = session().data().message(
				_peer->id,
				MsgId(_history[i].msgId))) {
			if (item->isSending()) {
				return false;
			}
			item->destroy();
		}
		if (_history[i].payloadUnreadable) {
			_retainedUnreadableHidden.insert(_history[i].msgId);
		}
		_randomIdToMsgId.remove(_history[i].randomId);
		WipeRecord(_history[i]);
		eraseRecordAt(i);
		return true;
	};
	if (!_evictValid) {
		_evictSending.clear();
		for (auto i = tail - 1; i >= 0; --i) {
			if (i >= _windowLo && !(i > _windowHi)) {
				continue;
			}
			if (!evictAt(i)) {
				_evictSending.insert(_history[i].msgId);
			}
		}
	} else {
		const auto sending = _evictSending;
		_evictSending.clear();
		for (const auto msgId : sending) {
			const auto found = ranges::lower_bound(
				_history,
				msgId,
				ranges::less(),
				&HistoryRecord::msgId);
			if (found == end(_history) || found->msgId != msgId) {
				continue;
			}
			const auto at = int(found - begin(_history));
			if (at >= tail
				|| (at >= _windowLo && !(at > _windowHi))) {
				continue;
			}
			if (!evictAt(at)) {
				_evictSending.insert(msgId);
			}
		}
		const auto segmentEnd = int(ranges::lower_bound(
			_history,
			boundMsgId,
			ranges::less(),
			&HistoryRecord::msgId)
			- begin(_history));
		const auto segmentBegin = int(ranges::lower_bound(
			_history,
			_evictBoundMsgId,
			ranges::less(),
			&HistoryRecord::msgId)
			- begin(_history));
		for (auto i = segmentEnd - 1; i >= segmentBegin; --i) {
			if (i >= _windowLo && !(i > _windowHi)) {
				continue;
			}
			if (i >= tail) {
				continue;
			}
			if (!evictAt(i)) {
				_evictSending.insert(_history[i].msgId);
			}
		}
	}
	_evictBoundMsgId = boundMsgId;
	_evictFrontMsgId = _history.empty()
		? LLONG_MIN
		: _history.front().msgId;
	_evictWindowLoMsgId = windowMsgId(_windowLo);
	_evictWindowHiMsgId = windowMsgId(_windowHi);
	_evictValid = true;
	_dematerializing = wasDematerializing;
	_replacingHistoryWindow = false;
}

void Chat::syncMaterializedHeads(const std::vector<HistoryRecord> &heads) {
	if (_history.size() == heads.size()) {
		auto unchanged = true;
		for (auto i = 0; i != int(heads.size()); ++i) {
			if (_history[i].msgId != heads[i].msgId) {
				unchanged = false;
				break;
			}
			const auto item = session().data().message(
				_peer->id,
				MsgId(heads[i].msgId));
			if (!item || !item->mainView()) {
				unchanged = false;
				break;
			}
		}
		if (unchanged) {
			return;
		}
	}
	_evictValid = false;
	auto ids = std::vector<int64>();
	ids.reserve(heads.size());
	for (const auto &head : heads) {
		ids.push_back(head.msgId);
	}
	auto &data = session().data();
	const auto history = this->history();
	auto remove = std::vector<FullMsgId>();
	auto uploading = std::vector<int64>();
	for (const auto &block : history->blocks) {
		for (const auto &view : block->messages) {
			const auto item = view->data();
			if (!ranges::binary_search(ids, item->id.bare)) {
				if (item->isSending()) {
					uploading.push_back(item->id.bare);
				} else if (!_owner->_failedFiles.contains(item->fullId())) {
					remove.push_back(item->fullId());
				}
			}
		}
	}
	const auto wasDematerializing = _dematerializing;
	_dematerializing = true;
	_replacingHistoryWindow = true;
	const auto restore = gsl::finally([&] {
		_dematerializing = wasDematerializing;
		_replacingHistoryWindow = false;
	});
	for (const auto &id : remove) {
		if (const auto item = data.message(id)) {
			item->destroy();
		}
	}
	ranges::sort(uploading);
	std::erase_if(_history, [&](HistoryRecord &record) {
		if (ranges::binary_search(ids, record.msgId)
			|| ranges::binary_search(uploading, record.msgId)) {
			return false;
		}
		if (record.payloadUnreadable) {
			_retainedUnreadableHidden.insert(record.msgId);
		}
		_randomIdToMsgId.remove(record.randomId);
		WipeRecord(record);
		return true;
	});
	_windowLo = _windowHi = -1;
	auto indexes = std::vector<int>();
	for (const auto &head : heads) {
		const auto at = cacheHead(head);
		if (!_history[at].payloadLoaded && head.payloadLoaded) {
			_history[at] = head;
		}
		indexes.push_back(at);
	}
	auto missing = std::vector<not_null<HistoryItem*>>();
	for (const auto index : indexes) {
		const auto &record = _history[index];
		const auto msgId = MsgId(record.msgId);
		if (const auto item = data.message(_peer->id, msgId)) {
			if (item->mainView()) {
				history->addCreatedLocalSliceBefore(msgId, missing);
				missing.clear();
			} else {
				missing.push_back(item);
			}
		} else if (const auto item = createMaterializedItem(record)) {
			missing.push_back(item);
		}
	}
	for (const auto &item : missing) {
		history->addCreatedLocalMessage(item);
	}
	refreshWindowReplies();
}

Task<Data::MessagesSlice> Chat::materializeAround(
		MsgId around,
		int before,
		int after,
		Fn<bool()> valid) {
	const auto visible = viewGuard();
	if (!visible() || (valid && !valid())) {
		co_return {};
	}
	if (_materializing || session().data().itemNotificationDispatching()) {
		for (const auto &id : _lastSlice.ids) {
			if (!recordAccessible(id.msg)) {
				co_return {};
			}
		}
		co_return _lastSlice;
	}
	_materializing = true;
	const auto defer = gsl::finally([&] { _materializing = false; });
	auto result = Data::MessagesSlice();
	const auto tail = co_await queryHeads({
		.limit = 1,
		.newestFirst = true,
	});
	if (!tail) {
		co_return result;
	}
	if (tail->empty()) {
		result.fullCount = result.skippedBefore = result.skippedAfter = 0;
		co_return _lastSlice = result;
	}
	const auto nearest = co_await queryHeads({
		.first = std::max<int64>(around.bare, 1),
		.limit = 1,
	});
	if (!nearest) {
		co_return result;
	}
	const auto anchor = nearest->empty() ? tail->front().msgId
		: nearest->front().msgId;
	constexpr auto available = kMaterializedWindowCap - 1;
	after = std::clamp(after, 0, available);
	before = std::clamp(
		before,
		0,
		available - std::min(after, available / 2));
	after = std::min(after, available - before);
	auto older = co_await queryHeads({
		.last = anchor - 1,
		.limit = before,
		.newestFirst = true,
	});
	auto newer = co_await queryHeads({ .first = anchor, .limit = after + 1 });
	if (!older || !newer || newer->empty()) {
		co_return result;
	}
	std::reverse(begin(*older), end(*older));
	const auto anchorIndex = int(older->size());
	older->insert(end(*older), begin(*newer), end(*newer));
	const auto beforePage = co_await queryHeads({
		.last = older->front().msgId - 1,
		.limit = 1,
	});
	if (!beforePage) {
		co_return result;
	}
	const auto pageSize = int(older->size());
	auto desired = *older;
	const auto firstGroup = older->front().groupedId;
	const auto lastGroup = older->back().groupedId;
	if (firstGroup) {
		const auto edge = co_await queryHeads({
			.last = older->front().msgId - 1,
			.limit = kAlbumEdgeLimit,
			.newestFirst = true,
		});
		if (edge) {
			for (const auto &record : *edge) {
				if (record.groupedId != firstGroup) {
					break;
				}
				desired.insert(begin(desired), record);
			}
		}
	}
	if (lastGroup && older->back().msgId < tail->front().msgId) {
		const auto edge = co_await queryHeads({
			.first = older->back().msgId + 1,
			.limit = kAlbumEdgeLimit,
		});
		if (edge) {
			for (const auto &record : *edge) {
				if (record.groupedId != lastGroup) {
					break;
				}
				desired.push_back(record);
			}
		}
	}
	const auto lastEdgeMsgId = desired.back().msgId;
	if (tail->front().msgId > desired.back().msgId) {
		desired.push_back(tail->front());
	}
	const auto wipe = gsl::finally([&] {
		for (auto &head : desired) {
			WipeRecord(head);
		}
	});
	if (!visible() || (valid && !valid())) {
		co_return {};
	}
	const auto loaded = co_await loadWindowPayloads(desired);
	if (!loaded || !visible() || (valid && !valid())) {
		co_return {};
	}
	// A reply target outside this window may still exist in local history.
	auto missing = base::flat_set<uint64>();
	for (const auto &record : desired) {
		if (record.replyToRandomId) {
			missing.emplace(record.replyToRandomId);
		}
	}
	if (!missing.empty()) {
		for (const auto &record : desired) {
			missing.remove(record.randomId);
		}
	}
	if (!missing.empty()) {
		const auto ids = std::vector<uint64>(begin(missing), end(missing));
		const auto targets = co_await queryHeads({
			.filter = HeadFilter::RandomId,
			.randomIds = ids,
			.limit = int(ids.size()) + 1,
		});
		if (!visible() || (valid && !valid())) {
			co_return {};
		}
		if (!targets || targets->size() > ids.size()) {
			// A failed or truncated lookup cannot establish absence.
			missing.clear();
		} else {
			for (const auto &target : *targets) {
				missing.remove(target.randomId);
			}
		}
	}
	const auto now = base::unixtime::now();
	std::erase_if(desired, [&](HistoryRecord &record) {
		if (!hidden(record.msgId) && !ExpiredAt(record.destroyAt, now)) {
			return false;
		}
		WipeRecord(record);
		return true;
	});
	const auto unreadCount = history()->unreadCountKnown()
		? std::optional(history()->unreadCount())
		: std::nullopt;
	history()->setUnreadCountSuppressed(true);
	const auto restoreUnread = gsl::finally([&] {
		history()->setUnreadCountSuppressed(false);
		if (unreadCount) {
			history()->setUnreadCount(*unreadCount);
		}
	});
	syncMaterializedHeads(desired);
	if (!missing.empty()) {
		for (const auto &record : desired) {
			if (!missing.contains(record.replyToRandomId)) {
				continue;
			}
			const auto item = session().data().message(
				_peer->id,
				MsgId(record.msgId));
			if (item
				&& !item->isService()
				&& !item->Has<HistoryMessageReply>()) {
				item->applyReplyTo({});
			}
		}
	}
	if (desired.empty()) {
		_windowLo = _windowHi = -1;
	} else {
		_windowLo = recordIndexByMsgId(MsgId(desired.front().msgId));
		_windowHi = recordIndexByMsgId(MsgId(lastEdgeMsgId));
	}
	const auto live = [&](int index) {
		const auto &head = (*older)[index];
		return recordAccessible(MsgId(head.msgId))
			&& recordMatches(head.msgId, head.randomId)
			&& session().data().message(_peer->id, MsgId(head.msgId));
	};
	auto nearestIndex = anchorIndex;
	while (nearestIndex < pageSize && !live(nearestIndex)) {
		++nearestIndex;
	}
	if (nearestIndex == pageSize) {
		nearestIndex = anchorIndex - 1;
		while (nearestIndex >= 0 && !live(nearestIndex)) {
			--nearestIndex;
		}
	}
	auto start = (nearestIndex >= 0) ? nearestIndex : anchorIndex;
	auto stop = start;
	if (nearestIndex >= 0) {
		result.nearestToAround = FullMsgId(
			_peer->id,
			MsgId((*older)[nearestIndex].msgId));
		++stop;
		while (start > 0 && live(start - 1)) {
			--start;
		}
		while (stop < pageSize && live(stop)) {
			++stop;
		}
		for (auto i = start; i < stop; ++i) {
			result.ids.emplace_back(_peer->id, MsgId((*older)[i].msgId));
		}
	}
	result.skippedBefore = beforePage->empty()
		? std::optional(start)
		: std::nullopt;
	if (tail->front().msgId <= older->back().msgId) {
		result.skippedAfter = pageSize - stop;
	}
	if (result.skippedBefore && result.skippedAfter) {
		result.fullCount = *result.skippedBefore
			+ (stop - start)
			+ *result.skippedAfter;
	}
	co_return _lastSlice = std::move(result);
}

} // namespace SecretChats
