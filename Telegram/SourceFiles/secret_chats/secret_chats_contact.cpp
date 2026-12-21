#include "secret_chats/secret_chats_contact.h"

#include "api/api_common.h"
#include "chat_helpers/message_field.h"
#include "data/data_media_types.h"
#include "data/data_secret_chat.h"
#include "data/data_user.h"
#include "history/history.h"
#include "history/history_item_helpers.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "secret_chats/secret_chats_chat.h"
#include "secret_chats/secret_chats_instance.h"
#include "ui/toast/toast.h"
#include "ui/item_text_options.h"

namespace SecretChats {

bool CanShareContact(const Data::SharedContact &contact) {
	return !contact.phoneNumber.isEmpty() && contact.vcard.isEmpty();
}

SecretApi::MTPDecryptedMessageMedia ContactMedia(
		const Data::SharedContact &contact) {
	return SecretApi::MTP_decryptedMessageMediaContact(
		MTP_string(contact.phoneNumber),
		MTP_string(contact.firstName),
		MTP_string(contact.lastName),
		MTP_int(0));
}

Task<bool> Chat::sendContact(
		const SecretApi::MTPDecryptedMessageMedia &media,
		const TextWithEntities &comment,
		MsgId replyTo,
		bool silent) {
	if (_state.state != State::Ready) {
		co_return false;
	}
	const auto send = [&]() -> Task<bool> {
		if (!comment.empty()) {
			const auto saved = co_await sendTextPart(
				comment,
				MsgId(),
				silent);
			if (!saved) {
				co_return false;
			}
		}
		co_return co_await enqueueInlineMedia(
			nullptr,
			media,
			replyTo,
			silent);
	};
	co_return co_await commitProtocolState(send);
}

void ShareContact(
		const Data::SharedContact &contact,
		const Api::SendAction &action,
		const TextWithTags &caption,
		Fn<void(bool)> done) {
	const auto report = [done = std::move(done)](bool sent) {
		if (done) {
			done(sent);
		} else if (!sent) {
			Ui::Toast::Show(tr::lng_secret_message_not_saved(tr::now));
		}
	};
	const auto history = action.history;
	const auto peer = history->peer->asSecretChat();
	const auto &options = action.options;
	if (!peer
		|| !CanShareContact(contact)
		|| options.scheduled
		|| options.sendAs
		|| options.shortcutId) {
		report(false);
		return;
	}
	auto &session = history->session();
	auto text = TextWithEntities{
		caption.text,
		TextUtilities::ConvertTextTagsToEntities(caption.tags),
	};
	TextUtilities::PrepareForSending(
		text,
		Ui::ItemTextOptions(history, session.user()).flags);
	const auto reply = action.replyTo.messageId;
	const auto replyTo = (reply.peer == peer->id) ? reply.msg : MsgId();
	auto bytes = size_t(text.text.size()
		+ contact.phoneNumber.size()
		+ contact.firstName.size()
		+ contact.lastName.size()) * sizeof(QChar);
	for (const auto &entity : text.entities) {
		bytes += sizeof(entity) + entity.data().size() * sizeof(QChar);
	}
	const auto media = ContactMedia(contact);
	const auto submit = [=]() -> Task<> {
		const auto chat = peer->session().secretChats().chatByRawId(
			peer->rawId());
		if (!chat) {
			report(false);
			co_return;
		}
		const auto sent = co_await chat->sendContact(
			media,
			text,
			replyTo,
			ShouldSendSilent(peer, options));
		report(sent);
	};
	if (!session.secretChats().enqueue(submit, bytes)) {
		report(false);
	}
}

} // namespace SecretChats
