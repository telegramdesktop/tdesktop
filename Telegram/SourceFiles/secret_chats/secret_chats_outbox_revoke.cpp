#include "secret_chats/secret_chats_outbox_revoke.h"

#include "base/call_delayed.h"
#include "base/unixtime.h"
#include "data/data_secret_chat.h"
#include "data/data_session.h"
#include "history/history.h"
#include "history/history_item.h"
#include "main/main_session.h"
#include "secret_chats/secret_chats_chat.h"
#include "secret_chats/secret_chats_chat_helpers.h"
#include "secret_chats/secret_chats_instance.h"
#include "secret_chats/secret_chats_lifetime.h"
#include "secret_chats/secret_chats_tl_view.h"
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

bool Chat::revokeOutgoing(
		Fn<bool(const OutboxOp&)> matches,
		OutboxCommit commit) {
	auto replacements = std::vector<OutboxOp>();
	for (const auto &op : _state.outbox) {
		if (op.service || !matches(op)) {
			continue;
		}
		auto &next = replacements.emplace_back();
		next.randomId = op.randomId;
		next.seq = op.seq;
		next.sent = op.sent;
		next.service = true;
		if (op.seq < _state.hisInSeqNo) {
			continue;
		}
		next.inSeqNo = op.inSeqNo;
		if (op.inSeqNo < 0 || op.inSeqNo > INT_MAX / 2 || op.seq > INT_MAX / 2
			|| _state.key.size() != kKeySize) {
			return false;
		}
		const auto plain = ChatHelpers::BuildWrapper(
			_state.hisLayer,
			2 * op.inSeqNo + xIn(),
			2 * op.seq + (1 - xIn()),
			SecretApi::MTP_decryptedMessageService(
				MTP_long(op.randomId),
				SecretApi::MTP_decryptedMessageActionNoop()));
		next.wrapper = Encrypt(
			bytes::make_span(_state.key),
			_state.keyFingerprint,
			bytes::make_span(plain),
			_state.out);
		next.wireEncrypted = true;
	}
	if (replacements.empty()) {
		return commit(nullptr);
	}
	if (!commit([&] {
		for (const auto &op : replacements) {
			if (!(op.wrapper.isEmpty()
					? outboxLogRemove(op.randomId)
					: outboxLogUpdate(op))) {
				return false;
			}
		}
		return true;
	})) {
		return false;
	}
	auto retired = std::vector<int32>();
	for (auto &next : replacements) {
		const auto send = !next.sent || _sendRequests.contains(next.randomId);
		cancelSendRequests(next.randomId);
		_sendRetries.remove(next.randomId);
		const auto i = ranges::lower_bound(
			_state.outbox,
			next.seq,
			ranges::less(),
			&OutboxOp::seq);
		if (i == end(_state.outbox) || i->seq != next.seq) {
			continue;
		}
		WipeAndClear(i->wrapper);
		if (next.wrapper.isEmpty()) {
			retired.push_back(next.seq);
		} else {
			*i = std::move(next);
			if (send) {
				sendOp(*i);
			}
		}
	}
	if (!retired.empty()) {
		std::erase_if(_state.outbox, [&](const OutboxOp &op) {
			return ranges::binary_search(retired, op.seq);
		});
	}
	return true;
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
	const auto op = opByRandomId(randomId);
	if (!op || op->service || op->sent) {
		return;
	} else if (op->seq < _state.hisInSeqNo) {
		finishSent(randomId, std::nullopt);
		return;
	}
	const auto msgId = op->msgId;
	auto head = readHead(msgId);
	const auto matches = [&](const OutboxOp &entry) {
		return entry.randomId == randomId;
	};
	const auto commit = [&](Fn<bool()> rewrite) {
		head->sendFailed = true;
		return session().local().secretChatTransaction([&] {
			return rewrite() && writeHead(*head);
		});
	};
	if (!head
		|| head->randomId != randomId
		|| !revokeOutgoing(matches, commit)) {
		base::call_delayed(1000, [weak = base::make_weak(this), randomId] {
			if (weak) {
				weak->failOutgoing(randomId);
			}
		});
		return;
	}
	if (const auto cached = cachedHead(msgId)) {
		cached->sendFailed = true;
	}
	if (const auto item = session().data().message(_peer->id, MsgId(msgId))
		; item && item->isSending()) {
		item->sendFailed();
	}
}

Storage::DeletionResult Chat::beginDeletion(
		Storage::details::PendingDeletion request,
		bool notifyPeer) {
	auto result = Storage::DeletionResult();
	revokeOutgoing([&](const OutboxOp &op) {
		return ranges::binary_search(
			request.targets,
			Storage::details::DeletionTarget{ op.msgId, op.randomId });
	}, [&](Fn<bool()> rewrite) {
		result = session().local().beginSecretChatDeletion(
			std::move(request),
			notifyPeer,
			std::move(rewrite));
		return result.accepted();
	});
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
	return cleared;
}

} // namespace SecretChats
