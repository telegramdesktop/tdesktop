/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "window/window_peer_menu_contact.h"

#include "apiwrap.h"
#include "base/weak_qptr.h"
#include "boxes/premium_limits_box.h"
#include "boxes/share_box.h"
#include "data/data_chat_participant_status.h"
#include "data/data_media_types.h"
#include "data/data_premium_limits.h"
#include "data/data_session.h"
#include "data/data_thread.h"
#include "data/data_user.h"
#include "history/history.h"
#include "history/history_item_helpers.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "secret_chats/secret_chats_contact.h"
#include "window/window_session_controller.h"

namespace Window {
namespace {

using SendContactCallback = Fn<void(
	const Api::SendAction &,
	const TextWithTags &,
	Fn<void(bool)>)>;

void ChooseContactRecipient(
		not_null<Window::SessionNavigation*> navigation,
		bool allowSecret,
		SendContactCallback send,
		Fn<void()> submitted = nullptr) {
	if (navigation->showFrozenError()) {
		return;
	}
	const auto show = navigation->uiShow();
	const auto box = std::make_shared<base::weak_qptr<Ui::BoxContent>>();
	const auto submit = [=](
			std::vector<not_null<Data::Thread*>> &&threads,
			Fn<bool()> checkPaid,
			TextWithTags &&comment,
			Api::SendOptions options,
			Data::ForwardOptions) {
		const auto session = &navigation->session();
		const auto limit = Data::PremiumLimits(
			session).captionLengthCurrent();
		const auto excess = int(comment.text.size()) - limit;
		if (excess > 0) {
			show->showBox(
				Box(
					CaptionLimitReachedBox,
					session,
					excess,
					nullptr));
			return;
		}
		for (const auto &thread : threads) {
			const auto error = GetErrorForSending(
				thread,
				{
					.text = &comment,
					.messagesCount = 1,
				});
			if (error) {
				Data::ShowSendErrorToast(
					navigation,
					thread->peer(),
					error);
				return;
			}
		}
		if (!checkPaid()) {
			return;
		}
		struct State {
			int pending = 0;
			bool failed = false;
		};
		const auto state = std::make_shared<State>();
		const auto finish = [=](bool sent) {
			state->failed |= !sent;
			if (!--state->pending && show->valid()) {
				show->showToast(state->failed
					? tr::lng_secret_forward_failed(tr::now)
					: tr::lng_share_done(tr::now));
			}
		};
		state->pending = 1;
		for (const auto &thread : threads) {
			const auto action = Api::SendAction::FromOutsideChat(
				thread,
				options);
			if (thread->peer()->isSecretChat()) {
				++state->pending;
				send(action, comment, finish);
			} else {
				send(action, comment, nullptr);
			}
		}
		if (*box) {
			(*box)->closeBox();
		}
		if (submitted) {
			submitted();
		}
		finish(true);
	};
	auto descriptor = ShareBox::Descriptor{
		.session = &navigation->session(),
		.countMessagesCallback = [](const TextWithTags &) { return 1; },
		.submitCallback = submit,
		.filterCallback = [=](not_null<Data::Thread*> thread) {
			return (allowSecret || !thread->peer()->isSecretChat())
				&& Data::CanSend(thread, ChatRestriction::SendOther);
		},
		.titleOverride = tr::lng_info_share_contact(),
		.moneyRestrictionError = ShareMessageMoneyRestrictionError(),
	};
	*box = show->show(Box<ShareBox>(std::move(descriptor)));
}

} // namespace

void PeerMenuShareContactBox(
		not_null<Window::SessionNavigation*> navigation,
		not_null<UserData*> user) {
	const auto send = [=](
			const Api::SendAction &action,
			const TextWithTags &caption,
			Fn<void(bool)> done) {
		user->session().api().shareContact(
			user,
			action,
			std::move(done),
			caption);
	};
	ChooseContactRecipient(
		navigation,
		!user->session().data().findContactPhone(user).isEmpty(),
		send);
}

void PeerMenuShareContactBox(
		not_null<Window::SessionNavigation*> navigation,
		const Data::SharedContact &contact,
		Fn<void()> submitted) {
	const auto send = [=](
			const Api::SendAction &action,
			const TextWithTags &caption,
			Fn<void(bool)> done) {
		if (action.history->peer->isSecretChat()) {
			SecretChats::ShareContact(
				contact,
				action,
				caption,
				std::move(done));
		} else {
			navigation->session().api().shareContact(
				contact,
				action,
				caption);
		}
	};
	ChooseContactRecipient(
		navigation,
		SecretChats::CanShareContact(contact),
		send,
		std::move(submitted));
}

} // namespace Window
