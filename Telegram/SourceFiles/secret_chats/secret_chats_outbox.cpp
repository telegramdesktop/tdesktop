#include "secret_chats/secret_chats_outbox.h"

#include "base/random.h"
#include "secret_chats/secret_chats_encryption.h"
#include "secret_chats/secret_chats_seq_no.h"
#include "secret_chats/secret_chats_tl_view.h"

namespace SecretChats {
namespace ChatHelpers {
namespace {

constexpr auto kWrapperRandomBytes = 15;

} // namespace

QByteArray BuildWrapper(
		ChatState &state,
		const SecretApi::MTPDecryptedMessage &message) {
	const auto wire = TakeOutgoingSeqNo(state);
	return BuildWrapper(state.hisLayer, wire.in, wire.out, message);
}

QByteArray BuildWrapper(
		int layer,
		int inSeqNo,
		int outSeqNo,
		const SecretApi::MTPDecryptedMessage &message) {
	auto randomBytes = QByteArray(kWrapperRandomBytes, Qt::Uninitialized);
	base::RandomFill(randomBytes.data(), randomBytes.size());
	const auto supported = std::clamp(
		layer,
		73,
		int(SecretApi::details::kCurrentLayer));
	const auto wrapped = SecretApi::MTPDecryptedMessageLayer(
		SecretApi::MTP_decryptedMessageLayer(
			MTP_bytes(randomBytes),
			MTP_int(supported),
			MTP_int(inSeqNo),
			MTP_int(outSeqNo),
			message));
	auto serialized = mtpBuffer();
	wrapped.write(serialized);
	return QByteArray(
		reinterpret_cast<const char*>(serialized.constData()),
		serialized.size() * sizeof(mtpPrime));
}

} // namespace ChatHelpers

namespace Outbox {
void Enqueue(ChatState &state, OutboxOp &&op) {
	auto wire = Encrypt(
		bytes::make_span(state.key),
		state.keyFingerprint,
		bytes::make_span(op.wrapper),
		state.out);
	WipeAndClear(op.wrapper);
	op.wrapper = std::move(wire);
	op.inSeqNo = state.inSeqNo;
	++state.keyOutCount;
	state.outbox.push_back(std::move(op));
}

void Rollback(ChatState &state) {
	auto &op = state.outbox.back();
	const auto seq = op.seq;
	WipeAndClear(op.wrapper);
	state.outSeqNo = seq;
	state.outbox.pop_back();
	--state.keyOutCount;
}

auto StoredWrapper(const OutboxOp &op, QByteArray entry)
-> base::expected<QByteArray, OutboxError> {
	auto stored = DeserializeOutboxOp(entry);
	WipeAndClear(entry);
	if (!stored
		|| stored->randomId != op.randomId
		|| stored->sent != op.sent
		|| stored->inSeqNo != op.inSeqNo
		|| stored->seq != op.seq
		|| stored->msgId != op.msgId
		|| stored->service != op.service
		|| stored->silent != op.silent
		|| stored->file != op.file) {
		if (stored) {
			WipeAndClear(stored->wrapper);
		}
		return base::make_unexpected(OutboxError::Invalid);
	}
	return std::move(stored->wrapper);
}

OutboxOp *Find(ChatState &state, uint64 randomId) {
	const auto i = ranges::find(state.outbox, randomId, &OutboxOp::randomId);
	return (i != end(state.outbox)) ? &*i : nullptr;
}

std::vector<uint64> Acknowledge(ChatState &state) {
	auto acknowledged = std::vector<uint64>();
	std::erase_if(state.outbox, [&](OutboxOp &op) {
		if (!op.sent || op.seq >= state.hisInSeqNo) {
			return false;
		}
		acknowledged.push_back(op.randomId);
		WipeAndClear(op.wrapper);
		return true;
	});
	return acknowledged;
}

bool CanFinish(
		const OutboxOp *op,
		const std::optional<EnvelopeFile> &file) {
	return op && !op->sent && !(op->service && file);
}

auto Finish(
		ChatState &state,
		uint64 randomId,
		const std::optional<EnvelopeFile> &file,
		const ReadWrapper &read)
-> base::expected<OutboxOp*, OutboxError> {
	const auto locate = [&] {
		return ranges::find(state.outbox, randomId, &OutboxOp::randomId);
	};
	auto staged = locate();
	Assert(staged != end(state.outbox));
	if ((file && !file->id) || staged->seq < state.hisInSeqNo) {
		WipeAndClear(staged->wrapper);
		state.outbox.erase(staged);
		return nullptr;
	}
	if (staged->storedCiphertext) {
		auto loaded = read(*staged);
		if (!loaded || loaded->isEmpty()) {
			return base::make_unexpected(OutboxError::Invalid);
		}
		staged = locate();
		if (staged == end(state.outbox)) {
			return base::make_unexpected(OutboxError::Invalid);
		}
		staged->wrapper = std::move(*loaded);
		staged->storedCiphertext = false;
	}
	staged->sent = true;
	if (file) {
		staged->file = {
			.kind = OutboxFileKind::Remote,
			.id = file->id,
			.accessHash = file->accessHash,
		};
	}
	return &*staged;
}

Failure OnFailure(
		base::flat_map<uint64, int> &retries,
		uint64 randomId,
		const QString &type) {
	if (type == u"ENCRYPTION_DECLINED"_q
		|| type == u"CHAT_ID_INVALID"_q
		|| type == u"ENCRYPTION_ID_INVALID"_q) {
		return Failure::Close;
	}
	const auto count = ++retries[randomId];
	return (type == u"MSG_WAIT_FAILED"_q && count <= 5)
		? Failure::Retry
		: Failure::Fail;
}

auto Replacement(
		const ChatState &state,
		const OutboxOp &op)
-> base::expected<OutboxOp, OutboxError> {
	auto next = OutboxOp();
	next.randomId = op.randomId;
	next.seq = op.seq;
	next.sent = op.sent;
	next.service = true;
	if (op.seq < state.hisInSeqNo) {
		return next;
	}
	next.inSeqNo = op.inSeqNo;
	if (op.inSeqNo < 0
		|| op.inSeqNo > INT_MAX / 2
		|| op.seq > INT_MAX / 2
		|| state.key.size() != kKeySize) {
		return base::make_unexpected(OutboxError::Invalid);
	}
	const auto parity = state.out ? 0 : 1;
	auto plain = ChatHelpers::BuildWrapper(
		state.hisLayer,
		2 * op.inSeqNo + parity,
		2 * op.seq + (1 - parity),
		SecretApi::MTP_decryptedMessageService(
			MTP_long(op.randomId),
			SecretApi::MTP_decryptedMessageActionNoop()));
	const auto wipePlain = gsl::finally([&] { WipeAndClear(plain); });
	next.wrapper = Encrypt(
		bytes::make_span(state.key),
		state.keyFingerprint,
		bytes::make_span(plain),
		state.out);
	return next;
}

std::vector<Pending> ApplyReplacements(
		ChatState &state,
		std::vector<OutboxOp> &&replacements,
		base::flat_map<uint64, int> &retries,
		const Fn<bool(uint64)> &inFlight) {
	auto retired = std::vector<int32>();
	auto pending = std::vector<Pending>();
	for (auto &next : replacements) {
		const auto send = !next.sent || inFlight(next.randomId);
		pending.push_back({
			next.randomId,
			next.seq,
			send && !next.wrapper.isEmpty(),
		});
		retries.remove(next.randomId);
		const auto i = ranges::lower_bound(
			state.outbox,
			next.seq,
			ranges::less(),
			&OutboxOp::seq);
		if (i == end(state.outbox) || i->seq != next.seq) {
			continue;
		}
		WipeAndClear(i->wrapper);
		if (next.wrapper.isEmpty()) {
			retired.push_back(next.seq);
		} else {
			*i = std::move(next);
		}
	}
	if (!retired.empty()) {
		std::erase_if(state.outbox, [&](const OutboxOp &op) {
			return ranges::binary_search(retired, op.seq);
		});
	}
	return pending;
}

} // namespace Outbox
} // namespace SecretChats
