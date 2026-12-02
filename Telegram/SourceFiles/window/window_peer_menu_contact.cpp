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
#include "data/data_thread.h"
#include "data/data_user.h"
#include "history/history_item_helpers.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "window/window_session_controller.h"

namespace Window {
namespace {

using SendContactCallback = Fn<void(
	const Api::SendAction &,
	const TextWithTags &)>;

void ChooseContactRecipient(
		not_null<Window::SessionNavigation*> navigation,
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
		for (const auto &thread : threads) {
			auto action = Api::SendAction(thread, options);
			action.clearDraft = false;
			send(action, comment);
		}
		if (*box) {
			(*box)->closeBox();
		}
		if (submitted) {
			submitted();
		}
		show->showToast(tr::lng_share_done(tr::now));
	};
	auto descriptor = ShareBox::Descriptor{
		.session = &navigation->session(),
		.countMessagesCallback = [](const TextWithTags &) { return 1; },
		.submitCallback = submit,
		.filterCallback = [](not_null<Data::Thread*> thread) {
			return Data::CanSend(
				thread,
				ChatRestriction::SendOther);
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
			const TextWithTags &caption) {
		user->session().api().shareContact(user, action, nullptr, caption);
	};
	ChooseContactRecipient(navigation, send);
}

void PeerMenuShareContactBox(
		not_null<Window::SessionNavigation*> navigation,
		const Data::SharedContact &contact,
		Fn<void()> submitted) {
	const auto send = [=](
			const Api::SendAction &action,
			const TextWithTags &caption) {
		navigation->session().api().shareContact(contact, action, caption);
	};
	ChooseContactRecipient(navigation, send, std::move(submitted));
}

} // namespace Window
