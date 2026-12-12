/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "data/data_external_gift_market_preview.h"
#include "data/data_star_gift.h"

#include <functional>
#include <memory>
#include <optional>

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

struct GetgemsPreviewSource {
	// UI-thread-only; see docs/getgems-market-integration.md.
	std::function<rpl::producer<std::optional<
		Data::ExternalGiftMarket::CatalogWindow>>(
		Data::ExternalGiftMarket::Scope, std::string, std::string)> load;
	std::function<void(Data::ExternalGiftMarket::Scope, std::string)> close;
	explicit operator bool() const { return bool(load) && bool(close); }
};

struct ResaleGiftsOptions {
	Data::ResaleGiftsFilter filter;
	bool tonShown = false;
	bool starsShown = false;
	bool fragmentShown = false;
	std::shared_ptr<Data::ExternalGiftMarket::PreviewCoordinator>
		getgemsPreview;
	GetgemsPreviewSource getgemsSource;
	bool nativeUnavailable = false;
	bool retryNativeOnOpen = false;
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
	Fn<void()> finishRequesting,
	GetgemsPreviewSource getgemsSource = {});

void AddResaleGiftsList(
	not_null<Window::SessionController*> window,
	not_null<PeerData*> peer,
	not_null<VerticalLayout*> container,
	Data::ResaleGiftsDescriptor descriptor,
	const ResaleGiftsOptions &options,
	Fn<bool(std::shared_ptr<Data::UniqueGift>)> bought = nullptr,
	Fn<void(int)> countChanged = nullptr,
	Fn<bool(std::shared_ptr<Data::UniqueGift>)> refused = nullptr);

} // namespace Ui
