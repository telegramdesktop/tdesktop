/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "boxes/gift_market_unlisted_box.h"

#include "api/api_premium.h"
#include "boxes/star_gift_box.h"
#include "boxes/star_gift_resale_box.h"
#include "data/data_user.h"
#include "info/peer_gifts/info_peer_gifts_common.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "settings/settings_credits_graphics.h"
#include "ui/layers/generic_box.h"
#include "ui/vertical_list.h"
#include "window/window_controller.h"
#include "window/window_session_controller.h"

#include "styles/style_credits.h"
#include "styles/style_layers.h"

namespace Ui {
namespace {

using Info::PeerGifts::GiftDescriptor;
using Info::PeerGifts::GiftTypeStars;

using FilterByAttribute = Fn<void(
	const Data::UniqueGift&,
	Data::GiftAttributeId,
	QString)>;

struct Group {
	GiftsDescriptor gifts;
	QString offset;
	rpl::event_stream<GiftsDescriptor> updated;
	rpl::lifetime loading;
	int index = 0;
	bool offerable = false;
};

struct State {
	std::vector<Data::UnlistedGiftsFilter> filters;
	Group offers = { .offerable = true };
	Group others;
	base::flat_set<CollectibleId> seen;
	int pending = 2;
};

void LoadMore(
		not_null<Main::Session*> session,
		not_null<State*> state,
		not_null<Group*> group,
		Fn<void()> ready = nullptr) {
	const auto count = int(state->filters.size());
	if (group->loading || group->index == count) {
		return;
	}
	group->loading = Api::UnlistedGiftsSlice(
		session,
		state->filters[group->index],
		group->offerable,
		group->offset
	) | rpl::on_next_done([=](Data::ResaleGiftsDescriptor &&slice) {
		group->loading.destroy();
		group->offset = slice.offset;
		if (group->offset.isEmpty()) {
			++group->index;
		}
		auto &list = group->gifts.list;
		const auto was = list.size();
		for (auto &gift : slice.list) {
			if (state->seen.emplace(gift.unique->id).second) {
				list.push_back(GiftTypeStars{
					.info = std::move(gift),
					.mine = true,
				});
			}
		}
		if (list.size() == was && group->index != count) {
			LoadMore(session, state, group, ready);
		} else if (ready) {
			ready();
		} else {
			group->updated.fire_copy(group->gifts);
		}
	}, [=] {
		group->loading.destroy();
	});
}

void AddGroup(
		not_null<GenericBox*> box,
		not_null<Window::SessionController*> window,
		not_null<State*> state,
		not_null<Group*> group,
		rpl::producer<QString> title,
		FilterByAttribute filterByAttribute) {
	if (group->gifts.list.empty()) {
		return;
	}
	const auto session = &window->session();
	const auto user = session->user();
	const auto container = box->verticalLayout();
	AddSubsectionTitle(container, std::move(title));
	container->add(MakeGiftsList({
		.window = window,
		.mode = GiftsListMode::Minimal,
		.peer = user,
		.gifts = group->updated.events_starting_with_copy(group->gifts),
		.loadMore = [=] { LoadMore(session, state, group); },
		.handler = [=](GiftDescriptor descriptor) {
			Expects(v::is<GiftTypeStars>(descriptor));

			const auto &gift = v::get<GiftTypeStars>(descriptor);
			const auto unique = gift.info.unique;
			auto actions = std::make_shared<Settings::UniqueGiftCoverActions>();
			actions->allowOffers = group->offerable;
			actions->filterByAttribute = crl::guard(box, [=](
					Data::GiftAttributeId id,
					QString name) {
				const auto callback = filterByAttribute;
				const auto selected = unique;
				box->closeBox();
				callback(*selected, id, name);
			});
			ShowResaleListingBox(window, gift, user, std::move(actions));
		},
	}));
}

void UnlistedGiftsBox(
		not_null<GenericBox*> box,
		not_null<Window::SessionController*> window,
		State &&loaded,
		FilterByAttribute filterByAttribute) {
	const auto state = box->lifetime().make_state<State>(std::move(loaded));
	const auto close = [=] { box->closeBox(); };

	box->setStyle(st::giftBox);
	box->setWidth(st::boxWideWidth);
	box->setMaxHeight(st::boxMaxListHeight);
	box->setTitle(tr::lng_gift_market_unlisted_title());
	box->addTopButton(st::boxTitleClose, close);

	AddGroup(
		box,
		window,
		state,
		&state->offers,
		tr::lng_gift_market_unlisted_offers(),
		filterByAttribute);
	AddGroup(
		box,
		window,
		state,
		&state->others,
		tr::lng_gift_market_unlisted_no_offers(),
		filterByAttribute);

	box->addButton(tr::lng_box_ok(), close);
}

} // namespace

rpl::lifetime ShowUnlistedGiftsBox(
		not_null<Window::SessionController*> window,
		std::vector<Data::UnlistedGiftsFilter> filters,
		FilterByAttribute filterByAttribute) {
	auto result = rpl::lifetime();
	const auto session = &window->session();
	const auto state = result.make_state<State>();
	state->filters = std::move(filters);
	const auto ready = crl::guard(window, [=] {
		if (--state->pending || window->window().locked()) {
			return;
		} else if (state->offers.gifts.list.empty()
			&& state->others.gifts.list.empty()) {
			window->showToast(tr::lng_gift_resale_search_none(tr::now));
			return;
		}
		window->show(Box(
			UnlistedGiftsBox,
			window,
			std::move(*state),
			filterByAttribute));
	});
	LoadMore(session, state, &state->offers, ready);
	LoadMore(session, state, &state->others, ready);
	return result;
}

} // namespace Ui
