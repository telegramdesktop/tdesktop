#include "secret_chats/secret_chats_chat_receipts.h"

#include "base/call_delayed.h"
#include "data/data_secret_chat.h"
#include "data/data_session.h"
#include "history/history.h"
#include "main/main_session.h"
#include "secret_chats/secret_chats_chat.h"
#include "secret_chats/secret_chats_instance.h"
#include "storage/storage_account.h"

namespace SecretChats {

void Chat::sendReadReceipt(TimeId date, int attempt) {
	constexpr auto kMaxRetries = 3;
	const auto retry = [weak = base::make_weak(this), date, attempt] {
		if (attempt >= kMaxRetries || !weak) {
			return;
		}
		base::call_delayed(1000 << attempt, [=] {
			if (weak) {
				weak->post([=]() -> Task<> {
					if (weak->_readTillDate == date
						&& weak->_state.state == State::Ready
						&& weak->_owner->updatesAllowed()) {
						weak->sendReadReceipt(date, attempt + 1);
					}
					co_return;
				});
			}
		});
	};
	_api.request(
		MTPmessages_ReadEncryptedHistory(
			inputChat(),
			MTP_int(date)
		)).done([=](const MTPBool &result) {
		if (!mtpIsTrue(result)) {
			retry();
		}
	}).fail([=](const MTP::Error &error) {
		if (error.code() < 0 || error.code() >= 500) {
			retry();
		}
	}).send();
}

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

bool Chat::deferReceipt(Ttl::Receipt receipt) {
	if (Ttl::DeferReceipt(_pendingReadReceipts, receipt)) {
		_owner->scheduleChatStorageRetry(id());
	}
	if (_pendingReadReceipts.size() > Storage::SecretChatQueue::kMaxJobs) {
		std::erase(_pendingReadReceipts, receipt);
		return false;
	}
	return true;
}

Task<> Chat::applyMessagesRead(Ttl::Receipt receipt) {
	if (receipt.through <= 0) {
		co_return;
	} else if (!_pendingReadReceipts.empty()) {
		const auto queued = deferReceipt(receipt);
		co_await retryReceipts();
		if (queued) {
			co_return;
		}
	}
	if (_pendingReadReceipts.empty()) {
		if (co_await writeReceipt(receipt)) {
			co_return;
		}
	}
	if (!deferReceipt(receipt)) {
		_owner->requestResync();
	}
}

Task<> Chat::retryReceipts() {
	constexpr auto kMaxPerPass = 16;
	for (auto i = 0; i != kMaxPerPass && !_pendingReadReceipts.empty(); ++i) {
		const auto receipt = _pendingReadReceipts.front();
		if (!co_await writeReceipt(receipt)) {
			break;
		}
		std::erase(_pendingReadReceipts, receipt);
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

Task<bool> Chat::writeReceipt(Ttl::Receipt receipt) {
	const auto latest = co_await queryHeads({
		.filter = HeadFilter::Outbound,
		.last = receipt.through,
		.maxDate = receipt.maxDate,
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
			.last = receipt.through,
			.maxDate = receipt.maxDate,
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
			receipt.readAt,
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
	if (!complete) {
		co_return false;
	}
	if (!co_await session().local().secretChatTransaction([&]()
			-> Task<bool> {
		if (!co_await writeDeadlines(deadlines)) {
			co_return false;
		}
		const auto deferred = co_await session().local()
			.deferSecretChatDeadlines(id(), std::move(pending));
		if (!deferred) {
			co_return false;
		}
		co_return co_await _owner->saveState(state);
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
