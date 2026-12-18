#include "secret_chats/secret_chats_chat_receipts.h"

#include "data/data_secret_chat.h"
#include "data/data_session.h"
#include "history/history.h"
#include "main/main_session.h"
#include "secret_chats/secret_chats_chat.h"
#include "secret_chats/secret_chats_instance.h"
#include "storage/storage_account.h"

namespace SecretChats {

void Chat::requestReadTill(
		std::optional<TimeId> date,
		MsgId till,
		TimeId observed) {
	if (!_pendingReadMarks.empty()) {
		const auto [last, mark] = _pendingReadMarks.back();
		if (last >= till.bare) {
			return;
		} else if (mark.observed == observed) {
			_pendingReadMarks.remove(last);
		}
	}
	if (_pendingReadMarks.size() == Storage::SecretChatQueue::kMaxJobs) {
		return;
	}
	_pendingReadMarks.emplace(till.bare, ReadMark{ date, observed });
	if (!_readingMarks) {
		_readingMarks = post([=] { return drainReadMarks(); });
	}
}

Task<> Chat::drainReadMarks() {
	_readingMarks = true;
	constexpr auto kMaxPerPass = 16;
	for (auto i = 0; i != kMaxPerPass && !_pendingReadMarks.empty(); ++i) {
		const auto [bound, mark] = _pendingReadMarks.front();
		auto till = bound;
		auto date = mark.date;
		if (!date) {
			const auto heads = co_await queryHeads({
				.filter = HeadFilter::Inbound,
				.last = bound,
				.limit = 1,
				.newestFirst = true,
			});
			if (!heads) {
				break;
			} else if (heads->empty()) {
				_pendingReadMarks.remove(bound);
				continue;
			}
			till = heads->front().msgId;
			date = heads->front().date;
		}
		co_await readUpToDate(*date, MsgId(till), mark.observed);
		if (_state.inboxReadTillId < till) {
			break;
		}
		_pendingReadMarks.remove(bound);
	}
	_readingMarks = false;
	if (!_pendingReadMarks.empty()) {
		_owner->scheduleChatStorageRetry(id());
	}
}

bool Chat::deferReceipt(TimeId maxDate, TimeId readAt) {
	if (Ttl::DeferReceipt(_pendingReadReceipts, maxDate, readAt)) {
		_owner->scheduleChatStorageRetry(id());
	}
	if (_pendingReadReceipts.size() > Storage::SecretChatQueue::kMaxJobs) {
		_pendingReadReceipts.remove(maxDate);
		return false;
	}
	return true;
}

Task<> Chat::applyMessagesRead(TimeId maxDate, TimeId readAt) {
	if (!_pendingReadReceipts.empty()) {
		const auto queued = deferReceipt(maxDate, readAt);
		co_await retryReceipts();
		if (queued) {
			co_return;
		}
	}
	if (!_pendingReadReceipts.empty()
		|| !co_await writeReceipt(maxDate, readAt)) {
		if (!deferReceipt(maxDate, readAt)) {
			_owner->requestResync();
		}
	}
}

Task<> Chat::retryReceipts() {
	constexpr auto kMaxPerPass = 16;
	for (auto i = 0; i != kMaxPerPass && !_pendingReadReceipts.empty(); ++i) {
		const auto [date, observed] = _pendingReadReceipts.front();
		if (!co_await writeReceipt(date, observed)) {
			break;
		}
		const auto current = _pendingReadReceipts.find(date);
		if (current != _pendingReadReceipts.end()
			&& current->second == observed) {
			_pendingReadReceipts.erase(current);
		}
	}
	if (!_pendingReadReceipts.empty()) {
		_owner->scheduleChatStorageRetry(id());
	}
}

void Chat::addOutboundDeadline(
		const HistoryRecord &record,
		TimeId when,
		base::flat_map<int64, TimeId> &deadlines,
		PendingDeadlines &pending) {
	if (record.sendFailed || !record.out) {
		return;
	}
	const auto op = opByRandomId(record.randomId);
	if (op && !op->sent) {
		if (!op->service
			&& op->msgId == record.msgId
			&& _state.state == State::Ready) {
			pending.push_back({ record.msgId, record.randomId, when });
		}
	} else if (!record.fileMissing) {
		deadlines.emplace(record.msgId, when);
	}
}

Task<bool> Chat::writeReceipt(TimeId maxDate, TimeId readAt) {
	const auto latest = co_await queryHeads({
		.filter = HeadFilter::Outbound,
		.maxDate = maxDate,
		.limit = 1,
		.newestFirst = true,
	});
	const auto readTillId = (latest && !latest->empty())
		? latest->front().msgId : int64(0);
	auto deadlines = base::flat_map<int64, TimeId>();
	auto pending = PendingDeadlines();
	auto complete = latest.has_value();
	auto first = int64(1);
	while (complete) {
		auto candidates = co_await queryHeads({
			.filter = HeadFilter::OutboxTtl,
			.first = first,
			.maxDate = maxDate,
			.limit = Ttl::kReadPage,
		});
		if (!candidates) {
			complete = false;
			break;
		} else if (candidates->empty()) {
			break;
		}
		const auto pageLast = candidates->back().msgId;
		complete = co_await collectReadDeadlines(
			*candidates,
			readAt,
			deadlines,
			&pending);
		if (!complete) {
			break;
		}
		first = pageLast + 1;
	}
	const auto advanced = (readTillId > _state.outboxReadTillId);
	if (complete && !advanced && deadlines.empty() && pending.empty()) {
		co_return true;
	}
	auto state = _state;
	const auto wipe = gsl::finally([&] { WipeState(state); });
	state.outboxReadTillId = std::max(state.outboxReadTillId, readTillId);
	if (!complete
		|| !co_await session().local().secretChatTransaction([&]()
			-> Task<bool> {
		co_return co_await writeDeadlines(deadlines)
			&& co_await session().local().deferSecretChatDeadlines(
				id(),
				std::move(pending))
			&& co_await _owner->saveState(state);
	})) {
		co_return false;
	}
	std::swap(_state, state);
	co_await publishDeadlines(deadlines);
	if (advanced) {
		if (const auto history = session().data().historyLoaded(_peer)) {
			history->outboxRead(MsgId(readTillId));
		}
	}
	co_return true;
}

} // namespace SecretChats
