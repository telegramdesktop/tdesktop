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

Task<InboundAdmission> DeliverEncrypted(
		not_null<Chat*> chat,
		const MTPEncryptedMessage &message,
		std::optional<int32> liveQts) {
	const auto admission = co_await message.match(
		[&](const MTPDencryptedMessage &data) -> Task<InboundAdmission> {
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
		co_return co_await chat->handleEncrypted(
			qba(data.vbytes()),
			data.vdate().v,
			file,
			liveQts);
	},
		[&](const MTPDencryptedMessageService &data)
			-> Task<InboundAdmission> {
		co_return co_await chat->handleEncrypted(
			qba(data.vbytes()),
			data.vdate().v,
			{});
	});
	if (admission != InboundAdmission::UnknownKey) {
		co_return admission;
	}
	const auto now = int64(base::unixtime::now());
	const auto keep = message.match([&](const auto &data) {
		const auto age = now - data.vdate().v;
		return age >= -kMaxUnknownKeyAge
			&& age <= kMaxUnknownKeyAge
			&& data.vbytes().v.size() <= kMaxUnknownKeyBytes;
	});
	co_return keep ? admission : InboundAdmission::Accepted;
}

Task<> Instance::handleUpdate(const MTPDupdateNewEncryptedMessage &data) {
	beginReplayPass();
	const auto replayPassGuard = gsl::finally([&] { endReplayPass(); });
	co_await start();
	if (!updatesAllowed()) {
		co_return;
	}
	const auto qts = data.vqts().v;
	if (_qts >= 0 && qts <= _qts) {
		co_return;
	}
	if (_inboundStorageRefused) {
		retainUpdate(data);
		scheduleDeletionRetry();
		co_return;
	}
	if (_qts >= 0 && qts != _qts + 1) {
		retainUpdate(data);
		if (!_qtsGapTimer.isActive()) {
			_qtsGapTimer.callOnce(kQtsGapWait);
		}
		co_return;
	}
	if (!co_await admitLiveMessage(data.vmessage(), qts)) {
		retainUpdate(data);
		_inboundStorageRefused = true;
		scheduleDeletionRetry();
		co_return;
	}
	co_await drainPendingMessages();
}

Task<> Instance::drainPendingMessages() {
	beginReplayPass();
	const auto replayPassGuard = gsl::finally([&] { endReplayPass(); });
	auto consumed = _pendingMessages.begin();
	while (consumed != _pendingMessages.end()
		&& int64(consumed->first) == int64(_qts) + 1) {
		if (!co_await admitLiveMessage(consumed->second, consumed->first)) {
			_inboundStorageRefused = true;
			scheduleDeletionRetry();
			break;
		}
		++consumed;
	}
	_pendingMessages.erase(_pendingMessages.begin(), consumed);
	const auto flushed = co_await flushSecretChatsQts();
	if (!flushed && !_inboundStorageRefused) {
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

Task<> Instance::applyClosedRpcError(not_null<Chat*> chat) {
	if (chat->state().discardAfterReplay
		|| delayDiscard(chat->rawId(), false)) {
		co_return;
	} else if (_initialDifferenceComplete) {
		co_await chat->applyDiscarded(false);
	} else {
		_earlyClosedChats.try_emplace(chat->rawId(), false);
	}
}

void Instance::beginDifference() {
	_waitingForDifference = true;
}

Task<> Instance::finishInitialDifference(int32 serverQts) {
	if (_inboundStorageRefused) {
		_pendingInitialDifferenceQts = std::max(
			_pendingInitialDifferenceQts,
			serverQts);
		co_return;
	}
	if (_resyncNeeded
		|| !updatesAllowed()
		|| (serverQts > 0 && qts() < serverQts)) {
		co_return;
	}
	_pendingInitialDifferenceQts = -1;
	_waitingForDifference = false;
	_initialDifferenceComplete = true;
	if (!_differenceDiscards.empty() || !_earlyClosedChats.empty()) {
		const auto delayed = base::take(_earlyClosedChats);
		co_await applyDifference({}, std::max(qts(), 0), delayed);
		if (_inboundStorageRefused) {
			_pendingInitialDifferenceQts = std::max(
				_pendingInitialDifferenceQts,
				serverQts);
		}
	}
}

Task<> Instance::applyDifference(
		const QVector<MTPEncryptedMessage> &messages,
		int32 stateQts,
		const base::flat_map<int32, bool> &discards) {
	for (const auto &[rawId, revoke] : discards) {
		cancelAcceptance(rawId);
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
		co_return;
	}
	beginReplayPass();
	const auto replayPassGuard = gsl::finally([&] { endReplayPass(); });
	co_await start();
	if (!updatesAllowed()) {
		co_return;
	}
	auto refused = QVector<MTPEncryptedMessage>();
	auto deferred = QVector<MTPEncryptedMessage>();
	auto deferredChats = base::flat_set<SecretChatId>();
	for (auto i = 0; i < messages.size();) {
		if (i
			&& _replayPassDepth == 1
			&& !_loading
			&& _differenceDiscards.empty()) {
			co_await _session->local().allowSecretLocalWork();
		}
		const auto tail = std::span(messages).subspan(i);
		const auto consumed = co_await tryTextBatch(tail);
		if (!consumed) {
			refused += messages.mid(i);
			break;
		} else if (*consumed) {
			i += *consumed;
			continue;
		}
		const auto &message = messages[i++];
		switch (co_await processMessage(message)) {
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
		&& (!_resyncNeeded || stateQts >= _recoveryQts)
		&& !_inboundStorageRefused) {
		if (!co_await saveDeferredInbound(
			deferred,
			std::nullopt,
			deferredChats)) {
			refused += deferred;
		} else {
			for (auto i = _differenceDiscards.begin();
					i != _differenceDiscards.end();) {
				const auto id = secretChatIdFromRawId(i->first);
				if (!co_await applyDifferenceDiscard(
						id,
						i->second,
						_replayPassBudget)) {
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
	auto saved = false;
	if (canAdvance) {
		saved = co_await advanceQts(stateQts, deferred, deferredChats);
	} else {
		saved = co_await saveDeferredInbound(
			deferred,
			std::nullopt,
			deferredChats);
	}
	if (!saved) {
		refused += deferred;
	}
	if (!saved || !refused.empty() || _inboundStorageRefused) {
		retainRefusedDifference(refused, stateQts);
		_inboundStorageRefused = true;
		scheduleDeletionRetry();
		co_return;
	}
	auto purged = _pendingMessages.begin();
	while (purged != _pendingMessages.end()
		&& purged->first <= _qts) {
		++purged;
	}
	_pendingMessages.erase(_pendingMessages.begin(), purged);
	co_await drainPendingMessages();
}

Task<bool> Instance::deferDifferenceDiscard(
		not_null<Chat*> chat,
		bool revoke) {
	if (!co_await chat->deferDiscard(revoke)) {
		co_return false;
	}
	scheduleDeferredInboundReplay(chat->id());
	if (!_discardReplayPosted) {
		_discardReplayPosted = postControl([=]() -> Task<> {
			_discardReplayPosted = false;
			if (updatesAllowed()) {
				if (!co_await retryDeferredInbound()) {
					scheduleDeletionRetry();
				}
			}
		});
	}
	co_return true;
}

Task<bool> Instance::applyDifferenceDiscard(
		SecretChatId id,
		bool revoke,
		int &budget) {
	const auto raw = rawIdFromSecretChatId(id);
	if (_acceptances.contains(raw)) {
		co_return co_await saveAcceptance(raw);
	}
	auto &local = _session->local();
	const auto chat = co_await loadStoredChat(id);
	if (!chat) {
		if (!local.hasStoredSecretChat(id)) {
			co_return true;
		}
		co_return !co_await local.retryableSecretChatReadError();
	}
	if (chat->state().state == State::Ready) {
		if (!_replayingDeferred.insert(id).second) {
			co_return false;
		}
		const auto guard = gsl::finally([&] {
			_replayingDeferred.remove(id);
			_replayDeferredAgain.remove(id);
		});
		auto afterId = _deferredReplayCursor.take(id).value_or(0);
		auto delivered = std::vector<std::pair<int64, uint64>>();
		auto deferred = (afterId != 0);
		auto initialSeq = chat->state().inSeqNo;
		if (!budget) {
			_deferredReplayCursor[id] = afterId;
			co_return co_await deferDifferenceDiscard(chat, revoke);
		}
		while (chat->state().state == State::Ready && budget > 0) {
			const auto limit = std::min(budget, kDeferredReplayBatch);
			const auto rows = co_await local.deferredSecretMessages(
				id,
				limit,
				afterId);
			if (!rows) {
				co_return false;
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
				const auto admission = co_await DeliverEncrypted(
					chat,
					*message);
				if (admission == InboundAdmission::RetryStorage) {
					co_return false;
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
					if (!co_await local.removeDeferredSecretMessages(
						id,
						delivered)) {
						co_return false;
					}
				} else if (!rows->empty()) {
					_deferredReplayCursor[id] = rows->back().id;
				}
				co_return co_await deferDifferenceDiscard(chat, revoke);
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
			if (!co_await local.removeDeferredSecretMessages(id, delivered)) {
				co_return false;
			}
			_replayDeferredAgain.remove(id);
			afterId = 0;
			delivered.clear();
			deferred = false;
			initialSeq = chat->state().inSeqNo;
		}
	}
	if (!co_await chat->applyDiscarded(revoke)) {
		co_return false;
	}
	_deferredInboundRetry.remove(id);
	_unknownKeyRetry.remove(id);
	_deferredReplayCursor.remove(id);
	co_return true;
}

Task<Chat*> Instance::loadStoredChat(SecretChatId id) {
	const auto rawId = rawIdFromSecretChatId(id);
	if (const auto existing = chatByRawId(rawId)) {
		co_return existing;
	} else if (_acceptances.contains(rawId)) {
		co_return nullptr;
	}
	auto &local = _session->local();
	if (!local.hasStoredSecretChat(id)) {
		co_return nullptr;
	}
	auto stored = co_await local.readSecretChatSession(id);
	if (!stored) {
		LOG(("SecretChats Error: could not read session %1.").arg(rawId));
		co_return nullptr;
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
		co_return nullptr;
	}
	LOG(("SecretChats Info: loaded chat %1, state %2, fingerprint %3."
		).arg(state->rawId)
		.arg(int(state->state))
		.arg(state->keyFingerprint));
	if (!co_await local.restoreSecretChatOutbox(id, state->outbox)) {
		LOG(("SecretChats Error: chat %1 has an unreadable outbox.")
			.arg(rawId));
		co_return nullptr;
	}
	const auto chat = co_await emplaceChat(std::move(*state));
	co_await chat->resume();
	co_return chat;
}

Task<InboundAdmission> Instance::processMessage(
		const MTPEncryptedMessage &message,
		std::optional<int32> liveQts) {
	const auto chatId = message.match([](const auto &data) {
		return data.vchat_id().v;
	});
	if (_testDropNext && _testDropNext == chatId) {
		_testDropNext = 0;
		LOG(("SecretChats Info: TEST dropped a message in chat %1."
			).arg(chatId));
		co_return InboundAdmission::Accepted;
	}
	const auto id = secretChatIdFromRawId(chatId);
	auto chat = chatByRawId(chatId);
	if (!chat && _acceptances.contains(chatId)) {
		co_return InboundAdmission::RetryStorage;
	}
	if (!chat) {
		chat = co_await loadStoredChat(id);
		if (chat) {
			co_await replayDeferredInbound(id);
		}
	}
	if (!chat) {
		co_return _session->local().hasStoredSecretChat(id)
			? InboundAdmission::Defer
			: InboundAdmission::Accepted;
	}
	if (chat->state().state != State::Closed
		&& (chat->state().state != State::Ready
			|| _deferredInboundRetry.contains(id))) {
		co_return InboundAdmission::Defer;
	}
	co_return co_await DeliverEncrypted(chat, message, liveQts);
}

Task<bool> Instance::advanceQts(
	int32 qts,
		const QVector<MTPEncryptedMessage> &deferred,
		const base::flat_set<SecretChatId> &deferredChats,
		bool persistQts) {
	if (persistQts || _session->local().secretChatsQts() < qts) {
		auto saved = false;
		if (deferred.empty()) {
			saved = co_await _session->local().writeSecretChatsQts(qts);
		} else {
			saved = co_await saveDeferredInbound(
				deferred,
				qts,
				deferredChats);
		}
		if (!saved) {
			co_return false;
		}
	}
	_qts = qts;
	if (!_receivedQueueTimer.isActive()) {
		_receivedQueueTimer.callOnce(kReceivedQueueDelay);
	}
	co_return true;
}

Task<bool> Instance::flushSecretChatsQts() {
	if (_qts <= _session->local().secretChatsQts()) {
		co_return true;
	}
	co_return co_await _session->local().writeSecretChatsQts(_qts);
}

Task<bool> Instance::admitLiveMessage(
	const MTPEncryptedMessage &message,
	int32 qts) {
	switch (co_await processMessage(message, qts)) {
	case InboundAdmission::Accepted:
		co_return co_await advanceQts(qts, {}, {}, false);
	case InboundAdmission::Defer:
		co_return co_await advanceQts(
			qts,
			{ message },
			{ secretChatIdFromRawId(message.match([](const auto &data) {
				return data.vchat_id().v;
			})) });
	case InboundAdmission::UnknownKey:
		co_return co_await advanceQts(qts, { message });
	case InboundAdmission::RetryStorage: co_return false;
	}
	Unexpected("Inbound admission");
}

Task<bool> Instance::saveDeferredInbound(
		const QVector<MTPEncryptedMessage> &messages,
		std::optional<int32> qts,
		const base::flat_set<SecretChatId> &deferredChats) {
	if (messages.empty()) {
		co_return true;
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
	if (!co_await _session->local().enqueueDeferredSecretMessages(
		rows,
		qts)) {
		co_return false;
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
	co_return true;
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

Task<> Instance::replayDeferredInbound(SecretChatId id) {
	if (_replayPassDepth > 0) {
		auto &budget = _replayPassBudget;
		auto advanced = false;
		if (budget <= 0) {
			scheduleDeferredInboundReplay(id);
			co_return;
		}
		const auto before = budget;
		co_await replayDeferredInbound(id, budget, advanced);
		if (budget == before) {
			--budget;
		}
		co_return;
	}
	auto budget = kReplayPassBudget;
	auto advanced = false;
	co_await replayDeferredInbound(id, budget, advanced);
}

Task<> Instance::replayDeferredInbound(
		SecretChatId id,
		int &budget,
		bool &advanced) {
	const auto raw = rawIdFromSecretChatId(id);
	if (_differenceDiscards.contains(raw)) {
		co_return;
	}
	if (budget <= 0) {
		scheduleDeferredInboundReplay(id);
		co_return;
	}
	if (const auto chat = chatByRawId(raw)
		; chat && chat->state().discardAfterReplay) {
		if (co_await applyDifferenceDiscard(
				id,
				chat->state().discardWithHistory,
				budget)) {
			advanced = true;
		} else {
			scheduleDeferredInboundReplay(id);
		}
		co_return;
	}
	if (!_replayingDeferred.insert(id).second) {
		_replayDeferredAgain.insert(id);
		co_return;
	}
	const auto guard = gsl::finally([&] { _replayingDeferred.remove(id); });
	do {
		co_await replayDeferredPage(id, budget, advanced);
	} while (_replayDeferredAgain.remove(id) && budget > 0);
	if (!budget) {
		scheduleDeferredInboundReplay(id);
	}
}

Task<> Instance::replayDeferredPage(
		SecretChatId id,
		int &budget,
		bool &advanced) {
	auto &local = _session->local();
	if (!local.hasStoredSecretChat(id)) {
		_deferredInboundRetry.remove(id);
		_unknownKeyRetry.remove(id);
		_deferredReplayCursor.remove(id);
		co_return;
	}
	const auto chat = co_await loadStoredChat(id);
	if (!chat) {
		scheduleDeferredInboundReplay(id);
		co_return;
	} else if (chat->state().state == State::Closed) {
		if (co_await local.clearDeferredSecretMessages(id)) {
			_deferredInboundRetry.remove(id);
			_unknownKeyRetry.remove(id);
			_deferredReplayCursor.remove(id);
			advanced = true;
		} else {
			scheduleDeferredInboundReplay(id);
		}
		co_return;
	} else if (chat->state().state != State::Ready) {
		_deferredInboundRetry.remove(id);
		_unknownKeyRetry.remove(id);
		_deferredReplayCursor.remove(id);
		co_return;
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
		const auto rows = co_await local.deferredSecretMessages(
			id,
			limit,
			afterId);
		if (!rows) {
			scheduleDeferredInboundReplay(id);
			co_return;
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
			co_return;
		}
		scheduleDeferredInboundReplay(id);
		auto delivered = std::vector<std::pair<int64, uint64>>();
		const auto flushDelivered = [&]() -> Task<bool> {
			if (delivered.empty()) {
				co_return true;
			} else if (!co_await local.removeDeferredSecretMessages(
				id,
				delivered)) {
				co_return false;
			}
			advanced = true;
			anyDelivered = true;
			co_return true;
		};
		auto page = QVector<MTPEncryptedMessage>();
		page.reserve(rows->size());
		for (const auto &row : *rows) {
			auto message = ParseDeferredMessage(id, row.value);
			if (!message) {
				break;
			}
			page.push_back(std::move(*message));
		}
		for (auto i = 0; i < int(rows->size()) && budget > 0;) {
			if (i
				&& _replayPassDepth <= 1
				&& !_loading
				&& _differenceDiscards.empty()) {
				co_await local.allowSecretLocalWork();
			}
			if (i >= page.size()) {
				LOG(("SecretChats Error: invalid deferred message in chat %1."
					).arg(id.bare));
				co_await flushDelivered();
				co_return;
			}
			const auto tail = std::span(std::as_const(page)).subspan(i);
			const auto consumed = co_await tryTextBatch(
				tail.first(std::min(tail.size(), size_t(budget))),
				{},
				true);
			if (!consumed) {
				co_await flushDelivered();
				co_return;
			} else if (*consumed) {
				budget -= *consumed;
				for (auto j = 0; j != *consumed; ++j, ++i) {
					const auto &row = rows->at(i);
					const auto &data = page[i].c_encryptedMessage();
					delivered.push_back({ row.id, data.vrandom_id().v });
				}
				continue;
			}
			const auto &row = rows->at(i);
			const auto &message = page[i++];
			--budget;
			const auto random = message.match([](const auto &data) {
				return data.vrandom_id().v; });
			const auto admission = co_await DeliverEncrypted(chat, message);
			if (admission == InboundAdmission::Defer) {
				keptDeferred = true;
				continue;
			} else if (admission == InboundAdmission::UnknownKey) {
				keptUnknownKey = true;
				continue;
			} else if (admission != InboundAdmission::Accepted) {
				co_await flushDelivered();
				co_return;
			}
			delivered.push_back({ row.id, random });
		}
		if (!co_await flushDelivered()) {
			co_return;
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

Task<bool> Instance::retryDeferredInbound() {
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
		co_await replayDeferredInbound(id, budget, advanced);
		if (budget == before) {
			--budget;
		}
	}
	co_return advanced;
}

void Instance::checkQtsGap() {
	if (!_pendingMessages.empty() || _inboundStorageRefused) {
		requestResync();
	}
}

Task<> Instance::sendReceivedQueue() {
	if (_qts < 0 || _qts == _ackedQts) {
		co_return;
	}
	if (!co_await flushSecretChatsQts()) {
		_receivedQueueTimer.callOnce(kReceivedQueueDelay);
		co_return;
	}
	_ackedQts = _qts;
	_session->api().request(
		MTPmessages_ReceivedQueue(MTP_int(_qts))).send();
}

}
