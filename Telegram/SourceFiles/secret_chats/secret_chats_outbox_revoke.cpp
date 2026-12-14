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
		OutboxCommit commit) -> base::expected<void, OutboxError> {
	auto replacements = std::vector<OutboxOp>();
	for (const auto &op : _state.outbox) {
		if (op.service || !matches(op)) {
			continue;
		}
		auto next = Outbox::Replacement(_state, op);
		if (!next) {
			return base::make_unexpected(next.error());
		}
		replacements.push_back(std::move(*next));
	}
	const auto write = [&] {
		for (const auto &op : replacements) {
			if (!(op.wrapper.isEmpty()
					? outboxLogRemove(op.randomId)
					: outboxLogUpdate(op))) {
				return false;
			}
		}
		return true;
	};
	if (!commit(replacements.empty() ? Fn<bool()>() : Fn<bool()>(write))) {
		return base::make_unexpected(OutboxError::StorageUnavailable);
	}
	auto pending = Outbox::ApplyReplacements(
		_state,
		std::move(replacements),
		_sendRetries,
		[&](uint64 id) { return _sendRequests.contains(id); });
	if (!pending.empty()) {
		afterProtocolCommit([this, pending = std::move(pending)] {
			for (const auto &action : pending) {
				cancelSendRequests(action.randomId);
				if (!action.send) {
					continue;
				}
				const auto i = ranges::lower_bound(
					_state.outbox,
					action.seq,
					ranges::less(),
					&OutboxOp::seq);
				if (i != end(_state.outbox) && i->seq == action.seq) {
					sendOp(*i);
				}
			}
		});
	}
	return {};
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

void Chat::failOutgoing(uint64 randomId) {
	if (_pendingSendFailures.contains(randomId)) {
		return;
	}
	const auto op = opByRandomId(randomId);
	if (!op || op->service || op->sent) {
		return;
	} else if (op->seq < _state.hisInSeqNo) {
		finishSent(randomId, std::nullopt);
		return;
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
	const auto rows = session().local().querySecretChatHeads(id(), {
		.first = msgId,
		.last = msgId,
		.limit = 1,
	});
	if (!rows) {
		if (session().local().retryableSecretChatReadError()) {
			retry();
		} else {
			LOG(("SecretChats Error: unrecoverable send failure in chat %1."
				).arg(rawId()));
			markSendFailed();
		}
		return;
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
	const auto commit = [&](Fn<bool()> rewrite) {
		if (mark) {
			head->sendFailed = true;
		}
		return session().local().secretChatTransaction([&] {
			return rewrite() && (!mark || writeHead(*head));
		}, &retryable);
	};
	const auto result = revokeOutgoing(matches, commit);
	if (!result) {
		if (result.error() == OutboxError::StorageUnavailable && retryable) {
			retry();
		} else {
			LOG(("SecretChats Error: unrecoverable send failure in chat %1."
				).arg(rawId()));
			markSendFailed();
		}
		return;
	} else if (!mark) {
		return;
	}
	markSendFailed();
}

Storage::DeletionResult Chat::beginDeletion(
		Storage::details::PendingDeletion request,
		bool notifyPeer) {
	auto result = Storage::DeletionResult();
	auto committed = false;
	const auto revoked = revokeOutgoing(
		[&](const OutboxOp &op) {
			return ranges::binary_search(
				request.targets,
				Storage::details::DeletionTarget{ op.msgId, op.randomId });
		},
		[&](Fn<bool()> rewrite) {
			committed = true;
			result = session().local().beginSecretChatDeletion(
				std::move(request),
				notifyPeer,
				std::move(rewrite));
			return result.accepted();
		});
	if (!revoked
		&& !committed
		&& revoked.error() == OutboxError::Invalid) {
		LOG(("SecretChats Error: unrecoverable deletion in chat %1."
			).arg(rawId()));
		result.progress = Storage::DeletionProgress::Invalid;
	}
	return result;
}

bool Chat::clearHistory(OutboxCommit commit) {
	const auto cleared = revokeOutgoing([](const OutboxOp &) {
		return true;
	}, [&](Fn<bool()> rewrite) {
		return commit([&] {
			return (!rewrite || rewrite()) && _owner->clearHistory(id());
		});
	});
	if (cleared) {
		historyCleared();
	}
	return cleared.has_value();
}

} // namespace SecretChats
