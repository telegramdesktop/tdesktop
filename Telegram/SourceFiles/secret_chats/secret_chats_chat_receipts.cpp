#include "secret_chats/secret_chats_chat_receipts.h"

#include "data/data_secret_chat.h"
#include "data/data_session.h"
#include "history/history.h"
#include "main/main_session.h"
#include "secret_chats/secret_chats_chat.h"
#include "secret_chats/secret_chats_instance.h"
#include "storage/storage_account.h"

namespace SecretChats {

void Chat::deferReceipt(TimeId maxDate, TimeId readAt) {
	if (Ttl::DeferReceipt(_pendingReadReceipts, maxDate, readAt)) {
		_owner->scheduleChatStorageRetry(id());
	}
}

Task<> Chat::applyMessagesRead(TimeId maxDate, TimeId readAt) {
	if (!_pendingReadReceipts.empty()) {
		deferReceipt(maxDate, readAt);
		co_await retryReceipts();
	} else if (!co_await writeReceipt(maxDate, readAt)) {
		deferReceipt(maxDate, readAt);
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
			true,
			deadlines);
		if (!complete) {
			break;
		}
		first = pageLast + 1;
	}
	const auto advanced = (readTillId > _state.outboxReadTillId);
	if (complete && !advanced && deadlines.empty()) {
		co_return true;
	}
	auto state = _state;
	const auto wipe = gsl::finally([&] { WipeState(state); });
	state.outboxReadTillId = std::max(state.outboxReadTillId, readTillId);
	if (!complete
		|| !co_await session().local().secretChatTransaction([&]()
			-> Task<bool> {
		co_return co_await writeDeadlines(deadlines)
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
