/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "boxes/star_gift_market_buttons.h"

#include "api/api_global_privacy.h"
#include "boxes/stacked_box_actions.h"
#include "boxes/star_gift_onchain_buy_box.h"
#include "boxes/transfer_gift_box.h"
#include "chat_helpers/compose/compose_show.h"
#include "data/data_changes.h"
#include "data/data_credits.h"
#include "data/data_user.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "ui/layers/generic_box.h"
#include "ui/widgets/buttons.h"
#include "ui/wrap/vertical_layout.h"
#include "ui/vertical_list.h"

#include "styles/style_giveaway.h"
#include "styles/style_layers.h"

namespace Ui {

void ShowBuyGiftListingBox(
		not_null<GenericBox*> box,
		std::shared_ptr<ChatHelpers::Show> show,
		std::shared_ptr<Data::UniqueGift> gift,
		bool forceTon,
		bool invoice,
		not_null<PeerData*> to,
		base::weak_ptr<OnchainBuyMemory> memory,
		Fn<void()> sent) {
	const auto close = crl::guard(box, [=] { box->closeBox(); });
	const auto paid = sent
		? Fn<void()>([=] {
			close();
			sent();
		})
		: nullptr;
	if (invoice) {
		ShowBuyResaleGiftBox(
			show,
			std::move(gift),
			forceTon,
			to,
			(paid ? Fn<void(bool)>() : [=](bool) { close(); }),
			paid);
	} else {
		ShowBuyOnchainGiftBox(
			show,
			std::move(gift),
			to,
			std::move(memory),
			(paid ? Fn<void()>() : close),
			OnchainBuyKind::Lot,
			nullptr,
			paid);
	}
}

Fn<void(not_null<PeerData*>)> SetupGiftMarketPicker(
		std::shared_ptr<ChatHelpers::Show> show,
		not_null<BoxContent*> picker,
		Fn<void(not_null<PeerData*>)> chosen) {
	const auto pending = picker->lifetime().make_state<PeerData*>(nullptr);
	const auto deliver = [=](not_null<PeerData*> peer) {
		crl::on_main(picker, [=] {
			if (*pending == peer && peer->isFullLoaded()) {
				*pending = nullptr;
				picker->closeBox();
				chosen(peer);
			}
		});
	};
	show->session().changes().peerUpdates(
		Data::PeerUpdate::Flag::FullInfo
	) | rpl::filter([=](const Data::PeerUpdate &update) {
		return (update.peer == *pending);
	}) | rpl::on_next([=](const Data::PeerUpdate &update) {
		deliver(update.peer);
	}, picker->lifetime());
	return [=](not_null<PeerData*> peer) {
		*pending = show->showFrozenError() ? nullptr : peer.get();
		if (!*pending) {
			return;
		} else if (peer->isFullLoaded()) {
			deliver(peer);
		} else {
			peer->updateFull();
		}
	};
}

not_null<RoundButton*> AddGiftMarketButtons(
		not_null<GenericBox*> box,
		std::shared_ptr<ChatHelpers::Show> show,
		const Data::CreditsHistoryEntry &entry,
		bool invoice,
		base::weak_ptr<OnchainBuyMemory> memory,
		Fn<void(Fn<void(not_null<PeerData*>, Fn<void()>)>)> sendAsGift) {
	const auto gift = entry.uniqueGift;
	const auto forceTon = entry.giftResaleForceTon;
	const auto pick = [=](not_null<PeerData*> to, Fn<void()> sent) {
		if (!box->isVisible()) {
			return; // a box shown above the listing supersedes the choice
		}
		using Type = Api::DisallowedGiftType;
		const auto user = to->asUser();
		if (user
			&& !user->isSelf()
			&& (user->disallowedGiftTypes() & Type::Unique)) {
			show->showToast(tr::lng_edit_privacy_gifts_restricted(tr::now));
			return;
		}
		ShowBuyGiftListingBox(
			box,
			show,
			gift,
			forceTon,
			invoice,
			to,
			memory,
			sent);
	};

	const auto &buttonSt = st::giveawayGiftCodeBox.button;
	const auto &padding = st::giveawayGiftCodeBox.buttonPadding;
	box->setStyle(st::giveawayGiftCodeBoxPinned);
	auto footer = object_ptr<VerticalLayout>(box);
	AddSkip(footer.data(), padding.top());
	auto stack = StackedBoxActions(
		footer.data(),
		QMargins(padding.left(), 0, padding.right(), 0));
	const auto result = stack.add(rpl::single(QString()), buttonSt);
	result->setFullRadius(buttonSt.fullRadius);
	stack.add(
		tr::lng_gift_market_send_as_gift(),
		st::giveawayGiftCodeBoxSendButton
	)->setClickedCallback([=] {
		sendAsGift(crl::guard(box, pick));
	});
	AddSkip(footer.data(), padding.bottom());
	box->setPinnedToBottomContent(std::move(footer));
	return result;
}

} // namespace Ui
