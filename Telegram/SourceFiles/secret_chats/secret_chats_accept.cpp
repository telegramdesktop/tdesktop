#include "secret_chats/secret_chats_accept.h"

#include "api/api_authorizations.h"
#include "apiwrap.h"
#include "data/data_session.h"
#include "main/main_session.h"
#include "mtproto/mtproto_dh_utils.h"
#include "secret_chats/secret_chats_chat.h"
#include "secret_chats/secret_chats_instance.h"
#include "storage/storage_account.h"

namespace SecretChats {

Task<> Instance::acceptRequested(const MTPDencryptedChatRequested &data) {
	const auto rawId = data.vid().v;
	const auto adminId = UserId(data.vadmin_id());
	if (!updatesAllowed()
		|| !adminId
		|| adminId.bare > PeerId::kChatTypeMask
		|| _acceptances.contains(rawId)
		|| !chatIdAvailable(rawId)
		|| UserId(data.vparticipant_id()) != _session->userId()
		|| adminId == _session->userId()) {
		co_return;
	}
	co_await start();
	if (!updatesAllowed() || !chatIdAvailable(rawId)) {
		co_return;
	} else if (_acceptances.size() >= Storage::SecretChatQueue::kMaxJobs) {
		requestResync();
		co_return;
	}

	const auto entry = std::make_shared<Acceptance>();
	_acceptances.emplace(rawId, entry);
	if (_session->api().authorizations().secretChatsDisabledHere()) {
		entry->decline = true;
		(void)co_await saveAcceptance(rawId);
		co_return;
	}
	const auto weak = std::weak_ptr<Acceptance>(entry);
	const auto accessHash = data.vaccess_hash().v;
	const auto date = data.vdate().v;
	const auto folderId = data.vfolder_id().value_or_empty();
	const auto ga = data.vg_a().v;
	const auto prepare = [=](
			const DhConfig &config,
			bytes::const_span random) -> Task<> {
		const auto pending = weak.lock();
		if (!pending) {
			co_return;
		} else if (!chatIdAvailable(rawId)) {
			_acceptances.remove(rawId);
			co_return;
		} else if (_session->api().authorizations()
				.secretChatsDisabledHere()) {
			pending->decline = true;
			(void)co_await saveAcceptance(rawId);
			co_return;
		}
		auto modexp = MTP::CreateModExp(config.g, config.p, random);
		auto computed = MTP::CreateAuthKey(
			bytes::make_span(ga),
			modexp.randomPower,
			config.p);
		bytes::set_with_const(modexp.randomPower, gsl::byte());
		if (computed.empty()) {
			_acceptances.remove(rawId);
			LOG(("SecretChats Error: bad g_a in request %1.").arg(rawId));
			co_return;
		}
		auto &state = pending->state;
		state.rawId = rawId;
		state.accessHash = accessHash;
		state.userId = adminId.bare;
		state.state = State::Accepting;
		state.date = date;
		state.folderId = folderId;
		state.hisLayer = kAssumedPeerLayer;
		state.dhPrime = QByteArray(
			reinterpret_cast<const char*>(config.p.data()),
			config.p.size());
		state.dhG = config.g;
		state.dhVersion = config.version;
		state.key = LeftPaddedKey(std::move(computed));
		state.keyFingerprint = KeyFingerprint(bytes::make_span(state.key));
		state.gaOrB = QByteArray(
			reinterpret_cast<const char*>(modexp.modexp.data()),
			modexp.modexp.size());
		(void)co_await saveAcceptance(rawId);
	};
	withDhConfig(prepare, [=](const QString &error) {
		if (!weak.expired()) {
			_acceptances.remove(rawId);
			LOG(("SecretChats Error: dhConfig for request %1 failed: %2"
				).arg(rawId)
				.arg(error));
		}
	});
}

void Instance::cancelAcceptance(int32 rawId) {
	const auto pending = _lockedEncryption.find(rawId);
	if (pending != _lockedEncryption.end()
		&& pending->second.type() == mtpc_encryptedChatRequested) {
		_lockedEncryption.erase(pending);
	}
	const auto i = _acceptances.find(rawId);
	if (i == end(_acceptances)) {
		return;
	}
	if (!i->second->state.rawId && !i->second->saved) {
		_acceptances.erase(i);
	} else {
		i->second->cancelled = true;
	}
}

Task<bool> Instance::saveAcceptance(int32 rawId) {
	const auto id = secretChatIdFromRawId(rawId);
	const auto pending = _acceptances.find(rawId)->second;
	if (!pending->saved && !chatIdAvailable(rawId)) {
		_acceptances.remove(rawId);
		co_return true;
	}
	const auto retry = [&] {
		scheduleChatStorageRetry(id);
		return false;
	};
	const auto check = [&] {
		pending->decline |= _session->api().authorizations()
			.secretChatsDisabledHere();
		pending->cancelled |= _differenceDiscards.contains(rawId)
			|| _recoveryDiscards.contains(rawId);
	};
	check();
	if (!pending->saved && !pending->decline && !pending->cancelled) {
		if (pending->state.state != State::Accepting) {
			co_return false;
		}
		pending->saved = co_await saveState(pending->state);
		check();
	}
	if (pending->decline || pending->cancelled) {
		WipeState(pending->state);
		const auto notify = !pending->cancelled;
		if (pending->saved) {
			const auto revoke = notify ? std::optional(false) : std::nullopt;
			if (!co_await _session->local().removeSecretChat(id, revoke)) {
				co_return retry();
			} else if (notify) {
				sendTombstonedDiscard(rawId, false);
			}
		} else if (notify) {
			if (!co_await discardWithTombstone(rawId, false)) {
				co_return retry();
			}
		}
	} else if (!pending->saved) {
		co_return retry();
	} else {
		const auto chat = co_await emplaceChat(std::move(pending->state));
		chat->post([=] { return chat->sendAccept(); });
	}
	_acceptances.remove(rawId);
	co_return true;
}

Task<> Chat::sendAccept() {
	if (_state.state != State::Accepting
		|| _pendingDiscard
		|| _owner->_differenceDiscards.contains(rawId())
		|| _owner->_recoveryDiscards.contains(rawId())) {
		co_return;
	}
	Expects(_state.key.size() == kKeySize);
	if (session().api().authorizations().secretChatsDisabledHere()) {
		co_await discard(false);
		co_return;
	}

	_api.request(
		MTPmessages_AcceptEncryption(
			MTP_inputEncryptedChat(
				MTP_int(_state.rawId),
				MTP_long(_state.accessHash)),
			MTP_bytes(_state.gaOrB),
			MTP_long(_state.keyFingerprint)
		)).done(
			[weak = base::make_weak(this)](const MTPEncryptedChat &result) {
				if (!weak) {
					return;
				}
				weak->post([=] { return weak->apply(result); });
			}).fail([weak = base::make_weak(this)](const MTP::Error &error) {
		if (!weak) {
			return;
		}
		const auto accepted
			= error.type() == u"ENCRYPTION_ALREADY_ACCEPTED"_q;
		weak->post([=]() -> Task<> {
			if (weak->_state.state != State::Accepting) {
				co_return;
			}
			if (accepted) {
				if (!co_await weak->becomeReady(weak->_state)) {
					weak->_retryResume = true;
					weak->_owner->scheduleChatStorageRetry(weak->id());
				}
			} else {
				co_await weak->applyDiscarded(false);
			}
		});
	}).send();
}

} // namespace SecretChats
