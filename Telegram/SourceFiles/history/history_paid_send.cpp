/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/history_paid_send.h"

#include "api/api_common.h"
#include "data/components/credits.h"
#include "data/data_histories.h"
#include "data/data_peer.h"
#include "data/data_session.h"
#include "history/history_item_helpers.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "storage/storage_account.h"
#include "window/window_undo_toast.h"

namespace HistoryView {
namespace {

constexpr auto kMinMessages = 3;
constexpr auto kMinStars = 100;

} // namespace

Fn<void()> WithPaidSendUndo(
		not_null<PeerData*> peer,
		const Api::SendOptions &options,
		SendPaymentDetails details,
		Fn<void()> send) {
	const auto session = &peer->session();
	if (!details.stars
		|| options.scheduled
		|| options.shortcutId
		|| options.suggest
		|| options.welcomeTemplate
		|| options.stakeNanoTon) {
		return send;
	}
	if ((details.messages < kMinMessages && details.stars < kMinStars)
		|| CreditsAmount(details.stars) > session->credits().balance()
		|| !session->local().isPeerTrustedPayForMessage(
			peer->id,
			peer->starsPerMessageChecked())) {
		return [=] {
			session->data().histories().commitPendingPaidSend(peer->id);
			send();
		};
	}
	return [=] {
		const auto batch = std::make_shared<Data::PaidSend>(peer);
		const auto histories = &session->data().histories();
		histories->collectPaidSend(batch, send);
		if (batch->empty()) {
			return;
		}
		const auto amount = tr::lng_payment_confirm_amount(
			tr::now,
			lt_count,
			details.stars,
			tr::rich);
		auto action = Window::UndoAction{
			.text = tr::lng_undo_paid_messages(
				tr::now,
				lt_count,
				details.messages,
				lt_amount,
				amount,
				tr::marked),
			.commit = [=] { histories->finishPaidSend(batch, true); },
			.undo = [=] { histories->finishPaidSend(batch, false); },
			.chat = peer,
			.iconLottie = u"star_reaction_toast"_q,
			.atTop = true,
			.dismissRequests = batch->commits(),
		};
		Window::ShowUndoToast(session, std::move(action));
	};
}

} // namespace HistoryView
