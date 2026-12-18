#include "secret_chats/secret_chats_inbound.h"

#include "api/api_updates.h"
#include "apiwrap.h"
#include "base/unixtime.h"
#include "main/main_session.h"
#include "secret_chats/secret_chats_chat.h"
#include "secret_chats/secret_chats_instance.h"
#include "secret_chats/secret_chats_store.h"
#include "secret_chats/secret_chats_tl_view.h"
#include "storage/storage_account.h"

namespace SecretChats {
namespace {

constexpr auto kReceivedQueueDelay = crl::time(1000);
constexpr auto kDeferredReplayBatch = 64;
constexpr auto kReplayPassBudget = 256;
constexpr auto kMaxUnknownKeyBytes = 256 * 1024;
constexpr auto kMaxUnknownKeyAge = 7 * 24 * 60 * 60;

[[nodiscard]] std::optional<MTPEncryptedMessage> ParseDeferredMessage(
		SecretChatId id,
		const QByteArray &value) {
	if (value.isEmpty() || value.size() % sizeof(mtpPrime)) {
		return std::nullopt;
	}
	const auto primes = PrimesView(value);
	auto from = primes.data();
	const auto end = from + primes.size();
	auto message = MTPEncryptedMessage();
	if (!message.read(from, end)
		|| from != end
		|| !message.match([&](const auto &data) {
			return secretChatIdFromRawId(data.vchat_id().v) == id;
		})) {
		return std::nullopt;
	}
	return message;
}

}

InboundAdmission DeliverEncrypted(
		not_null<Chat*> chat,
		const MTPEncryptedMessage &message,
		std::optional<int32> liveQts) {
	const auto admission = message.match(
		[&](const MTPDencryptedMessage &data) {
		const auto file = data.vfile().match([](
				const MTPDencryptedFile &data) {
			return EnvelopeFile{
				.id = data.vid().v,
				.accessHash = uint64(data.vaccess_hash().v),
				.size = int64(data.vsize().v),
				.dcId = data.vdc_id().v,
				.fingerprint = data.vkey_fingerprint().v,
			};
		}, [](const MTPDencryptedFileEmpty &) { return EnvelopeFile(); });
		return chat->handleEncrypted(
			qba(data.vbytes()),
			data.vdate().v,
			file,
			liveQts);
	},
		[&](const MTPDencryptedMessageService &data) {
		return chat->handleEncrypted(
			qba(data.vbytes()),
			data.vdate().v,
			{});
	});
	if (admission != InboundAdmission::UnknownKey) {
		return admission;
	}
	const auto now = int64(base::unixtime::now());
	const auto keep = message.match([&](const auto &data) {
		const auto age = now - data.vdate().v;
		return age >= -kMaxUnknownKeyAge
			&& age <= kMaxUnknownKeyAge
			&& data.vbytes().v.size() <= kMaxUnknownKeyBytes;
	});
	return keep ? admission : InboundAdmission::Accepted;
}

void Instance::handleUpdate(const MTPDupdateNewEncryptedMessage &data) {
	beginReplayPass();
	const auto replayPassGuard = gsl::finally([&] { endReplayPass(); });
	start();
	if (!updatesAllowed()) {
		return;
	}
	const auto qts = data.vqts().v;
	if (_qts >= 0 && qts <= _qts) {
		return;
	}
	if (_inboundStorageRefused) {
		if (_pendingMessages.size() < Instance::kMaxRefusedInbound) {
			_pendingMessages.emplace(qts, data.vmessage());
		}
		scheduleDeletionRetry();
		return;
	}
	if (_qts >= 0 && qts != _qts + 1) {
		if (_pendingMessages.size() < Instance::kMaxRefusedInbound) {
			_pendingMessages.emplace(qts, data.vmessage());
		}
		if (!_qtsGapTimer.isActive()) {
			_qtsGapTimer.callOnce(kQtsGapWait);
		}
		return;
	}
	if (!admitLiveMessage(data.vmessage(), qts)) {
		if (_pendingMessages.size() < Instance::kMaxRefusedInbound) {
			_pendingMessages.emplace(qts, data.vmessage());
		}
		_inboundStorageRefused = true;
		scheduleDeletionRetry();
		return;
	}
	drainPendingMessages();
}

void Instance::drainPendingMessages() {
	beginReplayPass();
	const auto replayPassGuard = gsl::finally([&] { endReplayPass(); });
	auto consumed = _pendingMessages.begin();
	while (consumed != _pendingMessages.end()
		&& int64(consumed->first) == int64(_qts) + 1) {
		if (!admitLiveMessage(consumed->second, consumed->first)) {
			_inboundStorageRefused = true;
			scheduleDeletionRetry();
			break;
		}
		++consumed;
	}
	_pendingMessages.erase(_pendingMessages.begin(), consumed);
	if (!flushSecretChatsQts() && !_inboundStorageRefused) {
		_inboundStorageRefused = true;
		scheduleDeletionRetry();
	}
	if (_pendingMessages.empty()) {
		_qtsGapTimer.cancel();
	} else if (!_qtsGapTimer.isActive()
		&& (_qts < 0
			|| _pendingMessages.begin()->first != _qts + 1)) {
		_qtsGapTimer.callOnce(kQtsGapWait);
	}
}

void Instance::applyClosedRpcError(not_null<Chat*> chat) {
	if (_initialDifferenceComplete) {
		chat->applyDiscarded(false);
	} else {
		_earlyClosedChats.emplace(chat->rawId());
	}
}

void Instance::finishInitialDifference(int32 serverQts) {
	if (_inboundStorageRefused) {
		_pendingInitialDifferenceQts = std::max(
			_pendingInitialDifferenceQts,
			serverQts);
		return;
	}
	if ((_initialDifferenceComplete && _differenceDiscards.empty())
		|| !updatesAllowed()
		|| (serverQts > 0 && qts() < serverQts)) {
		return;
	}
	_pendingInitialDifferenceQts = -1;
	_initialDifferenceComplete = true;
	for (const auto rawId : base::take(_earlyClosedChats)) {
		if (_differenceDiscards.try_emplace(rawId, false).second) {
			_deferredReplayCursor.remove(secretChatIdFromRawId(rawId));
		}
	}
	if (!_differenceDiscards.empty()) {
		applyDifference({}, std::max(qts(), 0));
		if (_inboundStorageRefused) {
			_pendingInitialDifferenceQts = std::max(
				_pendingInitialDifferenceQts,
				serverQts);
		}
	}
}

void Instance::applyDifference(
		const QVector<MTPEncryptedMessage> &messages,
		int32 stateQts,
		const base::flat_map<int32, bool> &discards) {
	for (const auto &[rawId, revoke] : discards) {
		if (!_differenceDiscards.contains(rawId)) {
			_deferredReplayCursor.remove(secretChatIdFromRawId(rawId));
		}
		_differenceDiscards[rawId] |= revoke;
		if (const auto chat = chatByRawId(rawId)) {
			chat->mergePendingDiscard(revoke, false);
		}
	}
	if (!_started && messages.empty() && _differenceDiscards.empty()) {
		if (stateQts > _qts && stateQts > 0) {
			_qts = stateQts;
		}
		return;
	}
	beginReplayPass();
	const auto replayPassGuard = gsl::finally([&] { endReplayPass(); });
	start();
	if (!updatesAllowed()) {
		return;
	}
	auto refused = QVector<MTPEncryptedMessage>();
	auto deferred = QVector<MTPEncryptedMessage>();
	auto deferredChats = base::flat_set<SecretChatId>();
	for (const auto &message : messages) {
		switch (processMessage(message)) {
		case InboundAdmission::Accepted: break;
		case InboundAdmission::Defer:
			deferredChats.insert(
				secretChatIdFromRawId(
					message.match([](const auto &data) {
						return data.vchat_id().v;
					})));
			deferred.push_back(message);
			break;
		case InboundAdmission::UnknownKey:
			deferred.push_back(message);
			break;
		case InboundAdmission::RetryStorage: refused.push_back(message);
			break;
		}
	}
	if (!_differenceDiscards.empty() && refused.empty()
		&& !_inboundStorageRefused) {
		if (!saveDeferredInbound(deferred, std::nullopt, deferredChats)) {
			refused += deferred;
		} else {
			for (auto i = _differenceDiscards.begin();
					i != _differenceDiscards.end();) {
				const auto id = secretChatIdFromRawId(i->first);
				if (!applyDifferenceDiscard(id, i->second)) {
					_inboundStorageRefused = true;
					++i;
				} else {
					i = _differenceDiscards.erase(i);
				}
			}
		}
		deferred.clear();
	}
	const auto canAdvance = refused.empty()
		&& !_inboundStorageRefused
		&& stateQts > 0
		&& stateQts > _qts;
	const auto saved = canAdvance
		? advanceQts(stateQts, deferred, deferredChats)
		: saveDeferredInbound(deferred, std::nullopt, deferredChats);
	if (!saved) {
		refused += deferred;
	}
	if (!saved || !refused.empty() || _inboundStorageRefused) {
		retainRefusedDifference(refused, stateQts);
		_inboundStorageRefused = true;
		scheduleDeletionRetry();
		return;
	}
	auto purged = _pendingMessages.begin();
	while (purged != _pendingMessages.end()
		&& purged->first <= _qts) {
		++purged;
	}
	_pendingMessages.erase(_pendingMessages.begin(), purged);
	drainPendingMessages();
}

bool Instance::applyDifferenceDiscard(SecretChatId id, bool revoke) {
	auto &local = _session->local();
	const auto chat = loadStoredChat(id);
	if (!chat) {
		return !local.hasStoredSecretChat(id)
			|| !local.retryableSecretChatReadError();
	}
	if (chat->state().state == State::Ready) {
		if (!_replayingDeferred.insert(id).second) {
			return false;
		}
		const auto guard = gsl::finally([&] {
			_replayingDeferred.remove(id);
			_replayDeferredAgain.remove(id);
		});
		auto afterId = _deferredReplayCursor.take(id).value_or(0);
		auto delivered = std::vector<std::pair<int64, uint64>>();
		auto deferred = (afterId != 0);
		auto initialSeq = chat->state().inSeqNo;
		auto &budget = _replayPassBudget;
		if (!budget) {
			_deferredReplayCursor[id] = afterId;
			return false;
		}
		while (chat->state().state == State::Ready && budget > 0) {
			const auto limit = std::min(budget, kDeferredReplayBatch);
			const auto rows = local.deferredSecretMessages(
				id,
				limit,
				afterId);
			if (!rows) {
				return false;
			}
			for (const auto &row : *rows) {
				if (budget <= 0) {
					break;
				}
				--budget;
				const auto message = ParseDeferredMessage(id, row.value);
				if (!message) {
					LOG(("SecretChats Error: invalid deferred message "
						"in chat %1.")
						.arg(id.bare));
					continue;
				}
				const auto admission = DeliverEncrypted(chat, *message);
				if (admission == InboundAdmission::RetryStorage) {
					return false;
				} else if (chat->state().state != State::Ready) {
					break;
				} else if (admission == InboundAdmission::Accepted) {
					const auto random = message->match([](const auto &data) {
						return data.vrandom_id().v;
					});
					delivered.emplace_back(row.id, random);
				} else {
					deferred = true;
				}
			}
			if (chat->state().state != State::Ready) {
				break;
			}
			if (!budget && (rows->size() == limit || deferred)) {
				if (!delivered.empty()) {
					if (!local.removeDeferredSecretMessages(id, delivered)) {
						return false;
					}
				} else if (!rows->empty()) {
					_deferredReplayCursor[id] = rows->back().id;
				}
				return false;
			}
			if (rows->size() == limit) {
				afterId = rows->back().id;
				continue;
			}
			if (!deferred
				|| delivered.empty()
				|| (initialSeq == chat->state().inSeqNo
					&& !_replayDeferredAgain.contains(id))) {
				break;
			}
			if (!local.removeDeferredSecretMessages(id, delivered)) {
				return false;
			}
			_replayDeferredAgain.remove(id);
			afterId = 0;
			delivered.clear();
			deferred = false;
			initialSeq = chat->state().inSeqNo;
		}
	}
	if (!chat->applyDiscarded(revoke)) {
		return false;
	}
	_deferredInboundRetry.remove(id);
	_unknownKeyRetry.remove(id);
	_deferredReplayCursor.remove(id);
	return true;
}

Chat *Instance::loadStoredChat(SecretChatId id) {
	const auto rawId = rawIdFromSecretChatId(id);
	if (const auto existing = chatByRawId(rawId)) {
		return existing;
	}
	auto &local = _session->local();
	if (!local.hasStoredSecretChat(id)) {
		return nullptr;
	}
	auto stored = local.readSecretChatSession(id);
	if (!stored) {
		LOG(("SecretChats Error: could not read session %1.").arg(rawId));
		return nullptr;
	}
	const auto wipe = gsl::finally([&] {
		WipeAndClear(stored->first);
		WipeAndClear(stored->second);
	});
	auto state = DeserializeState(stored->first);
	const auto wipeState = gsl::finally([&] {
		if (state) {
			WipeState(*state);
		}
	});
	if (!state
		|| state->rawId != rawId
		|| !ApplyStateKeys(
		*state,
		stored->second)
		|| !HasRequiredKeyMaterial(*state)) {
		LOG(("SecretChats Error: invalid session %1.").arg(rawId));
		return nullptr;
	}
	LOG(("SecretChats Info: loaded chat %1, state %2, fingerprint %3."
		).arg(state->rawId)
		.arg(int(state->state))
		.arg(state->keyFingerprint));
	if (!local.restoreSecretChatOutbox(id, state->outbox)) {
		LOG(("SecretChats Error: chat %1 has an unreadable outbox.")
			.arg(rawId));
		return nullptr;
	}
	const auto chat = emplaceChat(std::move(*state));
	chat->resume();
	return chat;
}

InboundAdmission Instance::processMessage(
		const MTPEncryptedMessage &message,
		std::optional<int32> liveQts) {
	const auto chatId = message.match([](const auto &data) {
		return data.vchat_id().v;
	});
	if (_testDropNext && _testDropNext == chatId) {
		_testDropNext = 0;
		LOG(("SecretChats Info: TEST dropped a message in chat %1."
			).arg(chatId));
		return InboundAdmission::Accepted;
	}
	const auto id = secretChatIdFromRawId(chatId);
	auto chat = chatByRawId(chatId);
	if (!chat) {
		chat = loadStoredChat(id);
		if (chat) {
			replayDeferredInbound(id);
		}
	}
	if (!chat) {
		return _session->local().hasStoredSecretChat(id)
			? InboundAdmission::Defer
			: InboundAdmission::Accepted;
	}
	if (chat->state().state != State::Closed
		&& (chat->state().state != State::Ready
			|| _deferredInboundRetry.contains(id))) {
		return InboundAdmission::Defer;
	}
	return DeliverEncrypted(chat, message, liveQts);
}

bool Instance::advanceQts(
	int32 qts,
		const QVector<MTPEncryptedMessage> &deferred,
		const base::flat_set<SecretChatId> &deferredChats,
		bool persistQts) {
	const auto saved = !persistQts
		|| (deferred.empty()
		? _session->local().writeSecretChatsQts(qts)
		: saveDeferredInbound(deferred, qts, deferredChats));
	if (!saved) {
		return false;
	}
	_qts = qts;
	if (!_receivedQueueTimer.isActive()) {
		_receivedQueueTimer.callOnce(kReceivedQueueDelay);
	}
	return true;
}

bool Instance::flushSecretChatsQts() {
	return _qts <= _session->local().secretChatsQts()
		|| _session->local().writeSecretChatsQts(_qts);
}

bool Instance::admitLiveMessage(
	const MTPEncryptedMessage &message,
	int32 qts) {
	switch (processMessage(message, qts)) {
	case InboundAdmission::Accepted: return advanceQts(qts, {}, {}, false);
	case InboundAdmission::Defer:
		return advanceQts(
			qts,
			{ message },
			{ secretChatIdFromRawId(message.match([](const auto &data) {
				return data.vchat_id().v;
			})) });
	case InboundAdmission::UnknownKey:
		return advanceQts(qts, { message });
	case InboundAdmission::RetryStorage: return false;
	}
	Unexpected("Inbound admission");
}

bool Instance::saveDeferredInbound(
		const QVector<MTPEncryptedMessage> &messages,
		std::optional<int32> qts,
		const base::flat_set<SecretChatId> &deferredChats) {
	if (messages.empty()) {
		return true;
	}
	using Record = Storage::Account::DeferredSecretMessage;
	auto rows = std::vector<Record>();
	rows.reserve(messages.size());
	for (const auto &message : messages) {
		auto buffer = mtpBuffer();
		message.write(buffer);
		rows.push_back(
			message.match(
			[&](const auto &data) {
			return Record{
				.chatId = secretChatIdFromRawId(data.vchat_id().v),
				.randomId = data.vrandom_id().v,
				.data = QByteArray(
					reinterpret_cast<const char*>(buffer.constData()),
					buffer.size() * sizeof(mtpPrime)),
			};
		}));
	}
	if (!_session->local().enqueueDeferredSecretMessages(rows, qts)) {
		return false;
	}
	for (const auto &row : rows) {
		const auto chat = chatByRawId(rawIdFromSecretChatId(row.chatId));
		if (!chat || chat->state().state == State::Ready) {
			if (deferredChats.contains(row.chatId)) {
				scheduleDeferredInboundReplay(row.chatId);
			} else {
				scheduleUnknownKeyReplay(row.chatId);
			}
		}
	}
	return true;
}

void Instance::scheduleDeferredInboundReplay(SecretChatId id) {
	_deferredInboundRetry.insert(id);
	scheduleDeletionRetry();
}

void Instance::scheduleUnknownKeyReplay(SecretChatId id) {
	_unknownKeyRetry.insert(id);
	scheduleDeletionRetry();
}

void Instance::beginReplayPass() {
	if (_replayPassDepth == 0) {
		_replayPassBudget = kReplayPassBudget;
	}
	++_replayPassDepth;
}

void Instance::endReplayPass() {
	if (_replayPassDepth > 0) {
		--_replayPassDepth;
	}
}

void Instance::replayDeferredInbound(SecretChatId id) {
	if (_replayPassDepth > 0) {
		auto &budget = _replayPassBudget;
		auto advanced = false;
		if (budget <= 0) {
			scheduleDeferredInboundReplay(id);
			return;
		}
		const auto before = budget;
		replayDeferredInbound(id, budget, advanced);
		if (budget == before) {
			--budget;
		}
		return;
	}
	auto budget = kReplayPassBudget;
	auto advanced = false;
	replayDeferredInbound(id, budget, advanced);
}

void Instance::replayDeferredInbound(
		SecretChatId id,
		int &budget,
		bool &advanced) {
	if (_differenceDiscards.contains(rawIdFromSecretChatId(id))) {
		return;
	}
	if (budget <= 0) {
		scheduleDeferredInboundReplay(id);
		return;
	}
	if (!_replayingDeferred.insert(id).second) {
		_replayDeferredAgain.insert(id);
		return;
	}
	const auto guard = gsl::finally([&] {
		_replayingDeferred.remove(id);
		if (_replayDeferredAgain.remove(id)) {
			replayDeferredInbound(id, budget, advanced);
		}
	});
	auto &local = _session->local();
	if (!local.hasStoredSecretChat(id)) {
		_deferredInboundRetry.remove(id);
		_unknownKeyRetry.remove(id);
		_deferredReplayCursor.remove(id);
		return;
	}
	const auto chat = loadStoredChat(id);
	if (!chat) {
		scheduleDeferredInboundReplay(id);
		return;
	} else if (chat->state().state == State::Closed) {
		if (local.clearDeferredSecretMessages(id)) {
			_deferredInboundRetry.remove(id);
			_unknownKeyRetry.remove(id);
			_deferredReplayCursor.remove(id);
			advanced = true;
		} else {
			scheduleDeferredInboundReplay(id);
		}
		return;
	} else if (chat->state().state != State::Ready) {
		_deferredInboundRetry.remove(id);
		_unknownKeyRetry.remove(id);
		_deferredReplayCursor.remove(id);
		return;
	}
	const auto cursorIt = _deferredReplayCursor.find(id);
	auto afterId = (cursorIt != end(_deferredReplayCursor))
		? cursorIt->second
		: int64(0);
	auto keptUnknownKey = false;
	auto keptDeferred = false;
	auto reachedEnd = false;
	auto anyDelivered = false;
	while (budget > 0 && chat->state().state == State::Ready) {
		const auto limit = std::min(budget, kDeferredReplayBatch);
		const auto rows = local.deferredSecretMessages(id, limit, afterId);
		if (!rows) {
			scheduleDeferredInboundReplay(id);
			return;
		} else if (rows->empty()) {
			if (afterId > 0) {
				_deferredReplayCursor.remove(id);
				if (keptUnknownKey || keptDeferred) {
					break;
				}
				afterId = 0;
				continue;
			}
			_deferredInboundRetry.remove(id);
			_unknownKeyRetry.remove(id);
			_deferredReplayCursor.remove(id);
			return;
		}
		scheduleDeferredInboundReplay(id);
		auto delivered = std::vector<std::pair<int64, uint64>>();
		const auto flushDelivered = [&] {
			if (delivered.empty()) {
				return true;
			} else if (!local.removeDeferredSecretMessages(id, delivered)) {
				return false;
			}
			advanced = true;
			anyDelivered = true;
			return true;
		};
		for (const auto &row : *rows) {
			const auto parsed = ParseDeferredMessage(id, row.value);
			if (!parsed) {
				LOG(("SecretChats Error: invalid deferred message in "
					"chat %1.")
					.arg(id.bare));
				flushDelivered();
				return;
			}
			const auto &message = *parsed;
			if (budget <= 0) {
				break;
			}
			--budget;
			const auto random = message.match([](const auto &data) {
				return data.vrandom_id().v; });
			const auto admission = DeliverEncrypted(chat, message);
			if (admission == InboundAdmission::Defer) {
				keptDeferred = true;
				continue;
			} else if (admission == InboundAdmission::UnknownKey) {
				keptUnknownKey = true;
				continue;
			} else if (admission != InboundAdmission::Accepted) {
				flushDelivered();
				return;
			}
			delivered.push_back({ row.id, random });
		}
		if (!flushDelivered()) {
			return;
		}
		if (!delivered.empty()) {
			_deferredReplayCursor.remove(id);
			afterId = 0;
			if (rows->size() < limit) {
				reachedEnd = !keptDeferred && !keptUnknownKey;
				break;
			}
			continue;
		}
		if (rows->size() < limit) {
			_deferredReplayCursor.remove(id);
			reachedEnd = true;
			break;
		}
		afterId = rows->back().id;
		_deferredReplayCursor[id] = afterId;
	}
	if (keptDeferred) {
		scheduleDeferredInboundReplay(id);
	} else if (keptUnknownKey) {
		_deferredInboundRetry.remove(id);
		scheduleUnknownKeyReplay(id);
	} else if (reachedEnd && !anyDelivered) {
		_deferredInboundRetry.remove(id);
		_unknownKeyRetry.remove(id);
	}
}

bool Instance::retryDeferredInbound() {
	auto ids = base::flat_set<SecretChatId>(_deferredInboundRetry);
	for (const auto id : _unknownKeyRetry) {
		ids.insert(id);
	}
	beginReplayPass();
	const auto replayPassGuard = gsl::finally([&] { endReplayPass(); });
	auto &budget = _replayPassBudget;
	auto advanced = false;
	auto i = _deferredReplayAfter
		? ranges::upper_bound(ids, *_deferredReplayAfter)
		: begin(ids);
	for (auto left = ids.size(); left != 0 && budget > 0; --left) {
		if (i == end(ids)) {
			i = begin(ids);
		}
		const auto id = *i++;
		_deferredReplayAfter = id;
		if (_differenceDiscards.contains(rawIdFromSecretChatId(id))) {
			continue;
		}
		const auto before = budget;
		replayDeferredInbound(id, budget, advanced);
		if (budget == before) {
			--budget;
		}
	}
	return advanced;
}

void Instance::checkQtsGap() {
	if (_inboundStorageRefused) {
		_session->updates().getDifference();
		return;
	}
	if (_pendingMessages.empty()) {
		return;
	}
	_pendingMessages.clear();
	_session->updates().getDifference();
}

void Instance::sendReceivedQueue() {
	if (_qts < 0 || _qts == _ackedQts) {
		return;
	}
	if (!flushSecretChatsQts()) {
		_receivedQueueTimer.callOnce(kReceivedQueueDelay);
		return;
	}
	_ackedQts = _qts;
	_session->api().request(
		MTPmessages_ReceivedQueue(MTP_int(_qts))).send();
}

}
