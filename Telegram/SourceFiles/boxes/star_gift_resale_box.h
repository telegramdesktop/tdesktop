/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "boxes/star_gift_onchain_buy_box.h"
#include "data/data_star_gift.h"

namespace Info::PeerGifts {
struct GiftTypeStars;
} // namespace Info::PeerGifts

namespace Main {
class SessionShow;
} // namespace Main

namespace Window {
class SessionController;
} // namespace Window

namespace Ui {

class VerticalLayout;
struct GiftMarketFilterRow;

struct ResaleGiftsOptions {
	Data::ResaleGiftsFilter filter;
	bool tonShown = false;
	bool starsShown = false;
	bool fragmentShown = false;
};

[[nodiscard]] ResaleGiftsOptions LookupResaleGiftsOptions(
	not_null<PeerData*> recipient,
	bool forCraft);

[[nodiscard]] bool ShouldShowResaleGifts(
	const ResaleGiftsOptions &options,
	const Data::ResaleGiftsDescriptor &first);

void ShowResaleGiftBoughtToast(
	std::shared_ptr<Main::SessionShow> show,
	not_null<PeerData*> to,
	const Data::UniqueGift &gift);

[[nodiscard]] rpl::lifetime ShowStarGiftResale(
	not_null<Window::SessionController*> controller,
	not_null<PeerData*> peer,
	uint64 giftId,
	QString title,
	Fn<void()> finishRequesting);

void AddResaleGiftsList(
	not_null<Window::SessionController*> window,
	not_null<PeerData*> peer,
	not_null<VerticalLayout*> container,
	Data::ResaleGiftsDescriptor descriptor,
	const ResaleGiftsOptions &options,
	Fn<bool(
		std::shared_ptr<Data::UniqueGift>,
		StartOnchainCraftDeposit)> bought = nullptr,
	Fn<void(int)> countChanged = nullptr,
	Fn<bool(std::shared_ptr<Data::UniqueGift>)> refused = nullptr);

void AddGiftMarketList(
	not_null<Window::SessionController*> window,
	not_null<VerticalLayout*> container,
	not_null<rpl::variable<Data::ResaleGiftsFilter>*> filter,
	not_null<rpl::variable<std::vector<GiftMarketFilterRow>>*> collections,
	Fn<void(Data::ResaleGiftsFilter)> apply);

[[nodiscard]] Data::ResaleGiftsFilter GiftMarketFilterWithCollections(
	Data::ResaleGiftsFilter filter,
	std::vector<uint64> ids);

} // namespace Ui
