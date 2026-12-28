#include "secret_chats/secret_chats_discard.h"

#include "apiwrap.h"
#include "base/weak_ptr.h"
#include "data/data_secret_chat.h"
#include "data/data_user.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "secret_chats/secret_chats_chat.h"
#include "secret_chats/secret_chats_instance.h"
#include "storage/storage_account.h"
#include "ui/boxes/confirm_box.h"
#include "window/window_session_controller.h"

#include "styles/style_layers.h"

namespace SecretChats {

std::optional<bool> Chat::discardOnRemoval(bool revoke) const {
	const auto pending = _pendingDiscard && _pendingDiscard->notifyServer;
	if (_state.state == State::Closed && !_state.discardPending && !pending) {
		return std::nullopt;
	}
	return revoke
		|| _pendingRevokes
		|| _state.discardWithHistory
		|| (pending && _pendingDiscard->deleteHistory);
}

void Chat::sendDiscard() {
	using Flag = MTPmessages_DiscardEncryption::Flag;
	const auto weak = base::make_weak(this);
	_discardConfirmed = false;
	_discardRequest = _api.request(
		MTPmessages_DiscardEncryption(
			MTP_flags(_state.discardWithHistory
				? Flag::f_delete_history
				: Flag(0)),
			MTP_int(_state.rawId)
		)).done([=](const MTPBool &, mtpRequestId request) {
		if (weak) {
			weak->confirmDiscard(request);
		}
	}).fail([=](const MTP::Error &error, mtpRequestId request) {
		if (!weak) {
			return;
		}
		LOG(("SecretChats Error: discardEncryption for %1 failed: %2."
			).arg(weak->rawId())
			.arg(error.type()));
		weak->confirmDiscard(request);
	}).send();
}

void Chat::confirmDiscard(mtpRequestId request) {
	if (_discardRequest == request) {
		_discardConfirmed = true;
		post([=] { return commitDiscard(request); });
	}
}

Task<> Chat::commitDiscard(mtpRequestId request) {
	if (_discardRequest != request || !_discardConfirmed) {
		co_return;
	}
	auto state = _state;
	const auto wipe = gsl::finally([&] { WipeState(state); });
	state.discardPending = false;
	if (co_await _owner->saveState(state)) {
		_state.discardPending = false;
		_discardRequest = 0;
		_discardConfirmed = false;
	} else {
		_retryResume = true;
		_owner->scheduleChatStorageRetry(id());
	}
}

Task<bool> Instance::discardWithTombstone(
		int32 rawId,
		bool deleteHistory) {
	auto &local = _session->local();
	const auto &tombstones = local.secretChatTombstones();
	const auto i = tombstones.find(rawId);
	const auto revoke = deleteHistory || (i != end(tombstones) && i->second);
	if (!co_await local.addSecretChatTombstone(rawId, revoke)) {
		co_return false;
	}
	sendTombstonedDiscard(rawId, revoke);
	co_return true;
}

void Instance::sendTombstonedDiscard(int32 rawId, bool deleteHistory) {
	using Flag = MTPmessages_DiscardEncryption::Flag;
	const auto flags = MTP_flags(
		deleteHistory ? Flag::f_delete_history : Flag(0));
	_confirmedTombstones.remove(rawId);
	_discardRequests[rawId] = _session->api().request(
		MTPmessages_DiscardEncryption(
			flags,
			MTP_int(rawId)
		)).done([=](const MTPBool &, mtpRequestId request) {
		confirmTombstone(rawId, request);
	}).fail([=](const MTP::Error &error, mtpRequestId request) {
		LOG(("SecretChats Error: discardEncryption for %1 failed: %2."
			).arg(rawId)
			.arg(error.type()));
		if (!error.type().startsWith(u"FLOOD_WAIT"_q)) {
			confirmTombstone(rawId, request);
		}
	}).send();
}

void Instance::confirmTombstone(int32 rawId, mtpRequestId request) {
	const auto i = _discardRequests.find(rawId);
	if (i != end(_discardRequests) && i->second == request) {
		_confirmedTombstones[rawId] = request;
		if (!postControl([=] { return retireTombstone(rawId, request); })) {
			scheduleDeletionRetry();
		}
	}
}

Task<> Instance::retireTombstone(int32 rawId, mtpRequestId request) {
	const auto i = _confirmedTombstones.find(rawId);
	if (i == end(_confirmedTombstones) || i->second != request) {
		co_return;
	}
	auto &local = _session->local();
	co_await local.removeSecretChatTombstone(rawId);
	if (local.secretChatTombstones().contains(rawId)) {
		scheduleDeletionRetry();
	} else {
		_confirmedTombstones.remove(rawId);
		_discardRequests.remove(rawId);
	}
}

bool CanReportSpam(not_null<SecretChatData*> chat) {
	const auto user = chat->user();
	return user && !chat->out() && !user->isSelf() && !user->isContact();
}

mtpRequestId Instance::reportSpam(
		not_null<SecretChatData*> peer,
		Fn<void(bool)> done) {
	const auto chat = chatByRawId(peer->rawId());
	if (!CanReportSpam(peer) || !chat || !chat->state().accessHash) {
		done(false);
		return 0;
	}
	return _session->api().request(MTPmessages_ReportEncryptedSpam(
		MTP_inputEncryptedChat(
			MTP_int(chat->rawId()),
			MTP_long(chat->state().accessHash))
	)).done([=](const MTPBool &result) {
		const auto reported = mtpIsTrue(result);
		if (reported) {
			postUserAction([=]() -> Task<> {
				co_await deleteChat(peer, false);
			});
		}
		done(reported);
	}).fail([=](const MTP::Error &) {
		done(false);
	}).send();
}

void ShowReportSecretChatBox(
		not_null<Window::SessionController*> controller,
		not_null<SecretChatData*> peer) {
	const auto weak = base::make_weak(controller);
	const auto confirmed = [=](Fn<void()> close) {
		close();
		crl::on_main(&peer->session(), [=] {
			auto &chats = peer->session().secretChats();
			chats.reportSpam(peer, [=](bool reported) {
				if (const auto strong = weak.get()) {
					strong->showToast(reported
						? tr::lng_report_spam_done(tr::now)
						: tr::lng_secret_chat_report_failed(tr::now));
					if (reported
						&& strong->activeChatCurrent().peer() == peer) {
						strong->showBackFromStack();
					}
				}
			});
		});
	};
	controller->show(Ui::MakeConfirmBox({
		.text = tr::lng_secret_chat_report_sure(),
		.confirmed = confirmed,
		.confirmText = tr::lng_report_spam_ok(),
		.confirmStyle = &st::attentionBoxButton,
	}));
}

} // namespace SecretChats
