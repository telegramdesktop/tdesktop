#include "secret_chats/secret_chats_inbound_batch.h"

#include "base/unixtime.h"
#include "main/main_session.h"
#include "secret_chats/secret_chats_chat.h"
#include "secret_chats/secret_chats_instance.h"
#include "secret_chats/secret_chats_rekey.h"
#include "storage/storage_account.h"

namespace SecretChats {
namespace {

constexpr auto kMaxMessages = 8;
constexpr auto kMaxBatchBytes = size_t(128 * 1024);
constexpr auto kMaxTextLength = 4096;

[[nodiscard]] int32 ChatIdOf(const MTPEncryptedMessage &message) {
	return message.match([](const auto &data) { return data.vchat_id().v; });
}

[[nodiscard]] bool Candidate(const MTPEncryptedMessage &message, int32 id) {
	if (message.type() != mtpc_encryptedMessage) {
		return false;
	}
	const auto &data = message.c_encryptedMessage();
	return data.vchat_id().v == id
		&& data.vfile().type() == mtpc_encryptedFileEmpty;
}

[[nodiscard]] Inbound::Effects InspectText(
		Fn<Task<bool>(const PendingInbound&)> apply) {
	return {
		.adoptKey = []() -> Task<bool> { co_return false; },
		.notifyLayer = []() -> Task<> { co_return; },
		.syncPeer = [] {},
		.discard = [](const QString &) -> Task<InboundAdmission> {
			co_return InboundAdmission::Defer;
		},
		.earlyResend = [](const auto &, const auto &) -> Task<bool> {
			co_return false;
		},
		.requestResend = [](Resend::Range) -> Task<bool> { co_return false; },
		.persist = [](ChatState &) -> Task<bool> { co_return false; },
		.apply = std::move(apply),
		.maybeRekey = []() -> Task<> { co_return; },
	};
}

} // namespace

bool Instance::enqueueLive(
		const MTPDupdateNewEncryptedMessage &data,
		size_t bytes) {
	auto &queue = _session->local().secretChatQueue();
	const auto &message = data.vmessage();
	const auto qts = data.vqts().v;
	if (const auto last = _lastLive.lock()
		; last
			&& last->messages.size() < kMaxMessages
		&& last->bytes + bytes <= kMaxBatchBytes
		&& last->firstQts + int64(last->messages.size()) == qts
		&& Candidate(message, ChatIdOf(last->messages.front()))
		&& queue.extendLast(last->ticket, bytes)) {
		last->messages.push_back(message);
		last->bytes += bytes;
		return true;
	}
	auto batch = std::make_shared<LiveBatch>();
	batch->messages.push_back(message);
	batch->firstQts = qts;
	batch->bytes = bytes;
	if (!queue.post(
			[=] { return processLive(*batch); },
			bytes,
			Storage::SecretChatQueue::Kind::Live)) {
		return false;
	}
	batch->ticket = queue.lastTicket();
	_lastLive = batch;
	return true;
}

Task<> Instance::processLive(const LiveBatch &batch) {
	const auto messages = std::span(batch.messages);
	for (auto i = 0; i < int(messages.size());) {
		const auto qts = batch.firstQts + i;
		if (qts > 0 && _qts == qts - 1 && _pendingMessages.empty()) {
			const auto count = co_await tryTextBatch(
				messages.subspan(i),
				qts);
			if (!count) {
				_inboundStorageRefused = true;
				scheduleDeletionRetry();
			} else if (*count) {
				i += *count;
				const auto stored = co_await advanceQts(
					batch.firstQts + (i - 1),
					{},
					{},
					false);
				Assert(stored);
				continue;
			}
		}
		const auto update = MTP_updateNewEncryptedMessage(
			messages[i++],
			MTP_int(qts));
		co_await handleUpdate(update.c_updateNewEncryptedMessage());
	}
}

Task<std::optional<int>> Instance::tryTextBatch(
		std::span<const MTPEncryptedMessage> messages,
		std::optional<int32> firstQts,
		bool replay) {
	if (messages.size() < 2
		|| !_started
		|| _locked
		|| _inboundStorageRefused
		|| !updatesAllowed()) {
		co_return 0;
	}
	const auto raw = ChatIdOf(messages.front());
	const auto chat = chatByRawId(raw);
	if (!chat
		|| raw == _testDropNext
		|| (!replay && _deferredInboundRetry.contains(chat->id()))
		|| !Candidate(messages[0], raw)
		|| !Candidate(messages[1], raw)) {
		co_return 0;
	}
	co_return co_await chat->commitTextBatch(messages, firstQts);
}

Task<std::optional<int>> Chat::commitTextBatch(
		std::span<const MTPEncryptedMessage> messages,
		std::optional<int32> firstQts) {
	if (_state.state != State::Ready
		|| _pendingDiscard
		|| _protocol.active()
		|| _state.rekeyState != RekeyState::None
		|| _preparedRekey
		|| !_state.oldKey.isEmpty()
		|| !_state.pendingInbound.empty()
		|| !_state.outbox.empty()
		|| _state.ttl
		|| (!_rekeyConfigPending
			&& Rekey::Due(_state, base::unixtime::now()))) {
		co_return 0;
	}
	auto state = _state;
	auto records = std::vector<HistoryRecord>();
	auto ids = std::vector<quint64>();
	const auto wipe = gsl::finally([&] {
		WipeState(state);
		for (auto &record : records) {
			WipeRecord(record);
		}
	});
	const auto stage = [&](const PendingInbound &message) -> Task<bool> {
		if (message.version != 2
			|| message.seq != state.inSeqNo
			|| message.ack != state.hisInSeqNo
			|| message.keyFingerprint != state.keyFingerprint
			|| message.layer != state.hisLayer) {
			co_return true;
		}
		const auto parsed = Inbound::Parse(message);
		if (!parsed || parsed->type() != SecretApi::mtpc_decryptedMessage) {
			co_return true;
		}
		const auto &data = parsed->c_decryptedMessage();
		const auto random = uint64(data.vrandom_id().v);
		if (!random
			|| data.vflags().v
			|| data.vttl().v
			|| _seenRandomIds.contains(random)
			|| _olderSeenRandomIds.contains(random)
			|| ranges::contains(ids, random)) {
			co_return true;
		}
		auto text = qs(data.vmessage());
		if (text.isEmpty() || text.size() > kMaxTextLength) {
			WipeAndClear(text);
			co_return true;
		}
		ids.push_back(random);
		records.push_back({
			.msgId = ++state.lastMsgId,
			.randomId = random,
			.unread = true,
			.date = message.date,
			.text = std::move(text),
		});
		const auto acknowledged = Inbound::Advance(state, message);
		Assert(acknowledged.empty());
		co_return true;
	};
	auto reader = Inbound(state, InspectText(stage));
	auto bytes = size_t(0);
	for (const auto &message : messages) {
		if (records.size() == kMaxMessages || !Candidate(message, rawId())) {
			break;
		}
		const auto &data = message.c_encryptedMessage();
		bytes += data.vbytes().v.size();
		if (bytes > kMaxBatchBytes) {
			break;
		}
		const auto previous = records.size();
		const auto result = co_await reader.receive(
			qba(data.vbytes()),
			data.vdate().v,
			{});
		if (result != InboundAdmission::Accepted
			|| records.size() == previous
			|| (!_rekeyConfigPending
				&& Rekey::Due(state, base::unixtime::now()))) {
			break;
		}
	}
	const auto count = int(records.size());
	if (count < 2) {
		co_return 0;
	}
	auto &local = session().local();
	const auto duplicates = co_await local.countSecretChatHeads(
		id(),
		{
			.filter = HeadFilter::RandomId,
			.randomIds = ids,
		});
	if (!duplicates) {
		co_return std::nullopt;
	} else if (*duplicates) {
		co_return 0;
	}
	const auto qts = firstQts
		? std::make_optional(*firstQts + (count - 1))
		: std::nullopt;
	const auto committed = co_await local.commitSecretChatInbound(
		qts,
		[&]() -> Task<bool> {
			for (auto &record : records) {
				if (!co_await writeRecord(record, false)) {
					co_return false;
				}
			}
			co_return co_await _owner->saveState(state);
		});
	if (!committed) {
		co_return std::nullopt;
	}
	std::swap(_state, state);
	_unparsableLayerNotified = false;
	const auto firstId = records.front().msgId;
	for (auto &record : records) {
		rememberRandomId(record.randomId);
		rememberItem(record.randomId, record.msgId);
		_history.push_back(std::move(record));
	}
	for (auto i = 0; i < count; ++i) {
		const auto index = recordIndexByMsgId(MsgId(firstId + i));
		materializeArrived(index);
	}
	co_await maybeRekey();
	co_return count;
}

} // namespace SecretChats
