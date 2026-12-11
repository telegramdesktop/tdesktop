/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/weak_ptr.h"

namespace ChatHelpers {
class Show;
} // namespace ChatHelpers

namespace Data {
struct CreditsHistoryEntry;
struct UniqueGift;
} // namespace Data

namespace Ui {

class BoxContent;
class GenericBox;
class RoundButton;
struct OnchainBuyMemory;

void ShowBuyGiftListingBox(
	not_null<GenericBox*> box,
	std::shared_ptr<ChatHelpers::Show> show,
	std::shared_ptr<Data::UniqueGift> gift,
	bool forceTon,
	bool invoice,
	not_null<PeerData*> to,
	base::weak_ptr<OnchainBuyMemory> memory,
	Fn<void()> sent = nullptr);

[[nodiscard]] Fn<void(not_null<PeerData*>)> SetupGiftMarketPicker(
	std::shared_ptr<ChatHelpers::Show> show,
	not_null<BoxContent*> picker,
	Fn<void(not_null<PeerData*>)> chosen);

[[nodiscard]] not_null<RoundButton*> AddGiftMarketButtons(
	not_null<GenericBox*> box,
	std::shared_ptr<ChatHelpers::Show> show,
	const Data::CreditsHistoryEntry &entry,
	bool invoice,
	base::weak_ptr<OnchainBuyMemory> memory,
	Fn<void(Fn<void(not_null<PeerData*>, Fn<void()>)>)> sendAsGift);

} // namespace Ui
