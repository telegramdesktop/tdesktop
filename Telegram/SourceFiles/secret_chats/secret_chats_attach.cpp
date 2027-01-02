#include "secret_chats/secret_chats_attach.h"

#include "api/api_common.h"
#include "api/api_sending.h"
#include "apiwrap.h"
#include "data/data_secret_chat.h"
#include "history/history.h"
#include "history/history_item_helpers.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "secret_chats/secret_chats_chat.h"
#include "secret_chats/secret_chats_instance.h"
#include "ui/toast/toast.h"

namespace SecretChats {

void SendLocation(Api::SendAction action, float64 lat, float64 lon) {
	const auto peer = action.history->peer->asSecretChat();
	Expects(peer != nullptr);

	action.clearDraft = false;
	peer->session().api().sendAction(action);
	const auto reply = action.replyTo.messageId;
	const auto replyTo = (reply.peer == peer->id) ? reply.msg : MsgId();
	const auto silent = ShouldSendSilent(peer, action.options);
	const auto failed = [] {
		Ui::Toast::Show(tr::lng_secret_message_not_saved(tr::now));
	};
	const auto submit = [=]() -> Task<> {
		const auto chat = peer->session().secretChats().chatByRawId(
			peer->rawId());
		if (chat) {
			const auto media = SecretApi::MTP_decryptedMessageMediaGeoPoint(
				MTP_double(lat),
				MTP_double(lon));
			if (co_await chat->sendInlineMedia(
					nullptr,
					media,
					replyTo,
					silent)) {
				co_return;
			}
		}
		failed();
	};
	if (!peer->session().secretChats().enqueue(submit)) {
		failed();
	}
}

void SendMusic(
		Api::MessageToSend &&message,
		const std::vector<Api::MusicSelectionItem> &items) {
	auto &action = message.action;
	const auto peer = action.history->peer->asSecretChat();
	Expects(peer != nullptr);

	action.clearDraft = false;
	const auto reply = action.replyTo.messageId;
	const auto replyTo = (reply.peer == peer->id) ? reply.msg : MsgId();
	const auto silent = ShouldSendSilent(peer, action.options);
	const auto batch = std::make_shared<DocumentBatch>();
	for (const auto &item : items) {
		peer->session().api().sendAction(action);
		peer->session().secretChats().sendExistingDocument(
			peer,
			item.document,
			base::take(message.textWithTags),
			replyTo,
			silent,
			nullptr,
			nullptr,
			batch);
	}
}

} // namespace SecretChats
