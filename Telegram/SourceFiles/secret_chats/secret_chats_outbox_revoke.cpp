#include "secret_chats/secret_chats_outbox_revoke.h"

#include "base/unixtime.h"
#include "data/data_secret_chat.h"
#include "data/data_session.h"
#include "history/history.h"
#include "history/history_item.h"
#include "main/main_session.h"
#include "secret_chats/secret_chats_chat.h"
#include "secret_chats/secret_chats_instance.h"
#include "secret_chats/secret_chats_lifetime.h"
#include "secret_chats/secret_chats_outbox.h"
#include "storage/storage_account.h"

namespace SecretChats {

void Chat::cancelSendRequests(uint64 randomId) {
	_pendingConfirmations.remove(randomId);
	if (auto requests = _sendRequests.take(randomId)) {
		for (const auto request : *requests) {
			_api.request(request).cancel();
			if (history()->sendRequestId == request) {
				history()->sendRequestId = 0;
			}
		}
	}
}

auto Chat::revokeOutgoing(
		Fn<bool(const OutboxOp&)> matches,
		OutboxCommit commit) -> Task<base::expected<void, OutboxError>> {
	auto replacements = std::vector<OutboxOp>();
	for (const auto &op : _state.outbox) {
		if (op.service || !matches(op)) {
			continue;
		}
		auto next = Outbox::Replacement(_state, op);
		if (!next) {
			co_return base::make_unexpected(next.error());
		}
		replacements.push_back(std::move(*next));
	}
	const auto write = [&]() -> Task<bool> {
		for (const auto &op : replacements) {
			auto updated = false;
			if (op.wrapper.isEmpty()) {
				updated = co_await outboxLogRemove(op.randomId);
			} else {
				updated = co_await outboxLogUpdate(op);
			}
			if (!updated) {
				co_return false;
			}
		}
		co_return true;
	};
	if (!co_await commit(replacements.empty()
		? Fn<Task<bool>()>()
		: Fn<Task<bool>()>(write))) {
		co_return base::make_unexpected(OutboxError::StorageUnavailable);
	}
	auto pending = Outbox::ApplyReplacements(
		_state,
		std::move(replacements),
		_sendRetries,
		[&](uint64 id) { return _sendRequests.contains(id); });
	if (pending.empty()) {
		co_return {};
	}
	auto dispatch = [this, pending = std::move(pending)]() -> Task<> {
		auto resend = base::flat_map<int32, uint64>();
		for (const auto &action : pending) {
			if (action.send) {
				resend.emplace(action.seq, action.randomId);
			}
		}
		auto previous = mtpRequestId(0);
		if (!resend.empty() && _state.state == State::Ready) {
			const auto first = resend.front().first;
			for (const auto &op : _state.outbox) {
				const auto i = _sendRequests.find(op.randomId);
				if (i == end(_sendRequests)) {
					continue;
				} else if (op.seq < first) {
					previous = i->second.back();
				} else if (!op.sent
					&& !_pendingConfirmations.contains(op.randomId)
					&& !_pendingSendFailures.contains(op.randomId)
					&& ranges::all_of(i->second, [&](mtpRequestId id) {
						return session().mtp().state(id) != MTP::RequestSent;
					})) {
					resend.emplace(op.seq, op.randomId);
				}
			}
			for (auto i = resend.rbegin(); i != resend.rend(); ++i) {
				cancelSendRequests(i->second);
			}
		}
		for (const auto &action : pending) {
			if (!resend.contains(action.seq)
				|| _state.state != State::Ready) {
				cancelSendRequests(action.randomId);
			}
		}
		if (_state.state == State::Ready && !resend.empty()) {
			if (!history()->sendRequestId) {
				history()->sendRequestId = previous;
			}
			for (const auto &[seq, randomId] : resend) {
				co_await sendStoredOp(randomId);
			}
		}
	};
	if (_protocol.active()) {
		_protocol.defer(std::move(dispatch));
	} else {
		co_await dispatch();
	}
	co_return {};
}

MessageFlag OutboxSendStatus(
		const ChatState &state,
		const HistoryRecord &record) {
	if (!record.out) {
		return {};
	} else if (record.sendFailed) {
		return MessageFlag::SendingFailed;
	}
	const auto i = ranges::find(
		state.outbox,
		record.randomId,
		&OutboxOp::randomId);
	return (record.fileMissing || (i != end(state.outbox) && !i->sent))
		? MessageFlag::BeingSent
		: MessageFlag();
}

Task<> Chat::failOutgoing(uint64 randomId) {
	if (_pendingSendFailures.contains(randomId)
		|| _pendingConfirmations.contains(randomId)) {
		co_return;
	}
	const auto op = opByRandomId(randomId);
	if (!op || op->service || op->sent) {
		co_return;
	} else if (op->seq < _state.hisInSeqNo) {
		co_await finishSent(randomId, 0, std::nullopt);
		co_return;
	}
	const auto msgId = op->msgId;
	const auto retry = [&] {
		_pendingSendFailures.emplace(randomId);
		_owner->scheduleChatStorageRetry(id());
	};
	const auto markSendFailed = [&] {
		if (const auto cached = cachedHead(msgId)) {
			cached->sendFailed = true;
		}
		if (const auto item = session().data().message(
			_peer->id,
			MsgId(msgId))
			; item && item->isSending()) {
			item->sendFailed();
		}
	};
	const auto rows = co_await session().local().querySecretChatHeads(
		id(),
		{
			.first = msgId,
			.last = msgId,
			.limit = 1,
		});
	if (!rows) {
		if (co_await session().local().retryableSecretChatReadError()) {
			retry();
		} else {
			LOG(("SecretChats Error: unrecoverable send failure in chat %1."
				).arg(rawId()));
			markSendFailed();
		}
		co_return;
	}
	auto head = rows->empty()
		? std::nullopt
		: DeserializeHead(rows->front().value);
	const auto mark = head
		&& head->msgId == msgId
		&& head->randomId == randomId;
	const auto matches = [&](const OutboxOp &entry) {
		return entry.randomId == randomId;
	};
	auto retryable = true;
	const auto commit = [&](Fn<Task<bool>()> rewrite) -> Task<bool> {
		if (mark) {
			head->sendFailed = true;
		}
		co_return co_await session().local().secretChatTransaction(
			[&]()
			-> Task<bool> {
			if (!co_await rewrite()) {
				co_return false;
			} else if (!mark) {
				co_return true;
			}
			if (!co_await writeHead(*head)) {
				co_return false;
			} else if (!head->ttl) {
				co_return true;
			}
			const auto applied = co_await session().local()
				.applyDeferredSecretChatDeadline(id(), msgId, randomId);
			co_return applied.has_value();
		},
			&retryable);
	};
	const auto result = co_await revokeOutgoing(matches, commit);
	if (!result) {
		if (result.error() == OutboxError::StorageUnavailable && retryable) {
			retry();
		} else {
			LOG(("SecretChats Error: unrecoverable send failure in chat %1."
				).arg(rawId()));
			markSendFailed();
		}
		co_return;
	} else if (!mark) {
		co_return;
	}
	markSendFailed();
}

Task<Storage::DeletionResult> Chat::beginDeletion(
		Storage::details::PendingDeletion request) {
	const auto notifyPeer = Deletion::NotifyPeer(request, _state.state);
	auto removals = cacheRemovals(request);
	const auto cleanup = !removals.empty();
	auto result = Storage::DeletionResult();
	auto committed = false;
	const auto revoked = co_await revokeOutgoing(
		[&](const OutboxOp &op) { return Deletion::Matches(request, op); },
		[&](Fn<Task<bool>()> rewrite) -> Task<bool> {
			committed = true;
			if (cleanup) {
				rewrite = [&, write = std::move(rewrite)]() -> Task<bool> {
					if (write) {
						if (!co_await write()) {
							co_return false;
						}
					}
					co_return co_await session().local()
						.deferSecretCacheRemovals(id(), std::move(removals));
				};
			}
			result = co_await session().local().beginSecretChatDeletion(
				std::move(request),
				notifyPeer,
				std::move(rewrite));
			co_return result.accepted();
		});
	if (!revoked
		&& !committed
		&& revoked.error() == OutboxError::Invalid) {
		LOG(("SecretChats Error: unrecoverable deletion in chat %1."
			).arg(rawId()));
		result.progress = Storage::DeletionProgress::Invalid;
	}
	if (cleanup && result.accepted()) {
		scheduleCacheCleanup();
	}
	co_return result;
}

Task<bool> Chat::clearHistory(OutboxCommit commit) {
	const auto cleared = co_await revokeOutgoing(
		[](const OutboxOp &) { return true; },
		[&](Fn<Task<bool>()> rewrite) -> Task<bool> {
		co_return co_await commit([&]() -> Task<bool> {
			if (rewrite) {
				if (!co_await rewrite()) {
					co_return false;
				}
			}
			co_return co_await _owner->clearHistory(id());
		});
	});
	if (cleared) {
		afterProtocolCommit([=] { historyCleared(); });
	}
	co_return cleared.has_value();
}

} // namespace SecretChats
