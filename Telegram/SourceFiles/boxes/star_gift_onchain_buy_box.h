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
struct UniqueGift;
} // namespace Data

namespace Main {
class Session;
} // namespace Main

namespace Wallet {
struct KeyAuthorization;
} // namespace Wallet

namespace Ui {

class GenericBox;

inline constexpr auto kCraftMoveFee = int64(10'000'000);

struct OnchainBuyMemory final : base::has_weak_ptr {
	bool withdrawalDisabled = false;
};

enum class OnchainBuyRefusal : uchar {
	None,
	SaleFlagsInvalid,
	NotOnchainLot,
	WalletUnavailable,
	SupportMode,
	SlugMissing,
	OwnGift,
};

enum class OnchainBuyKind : uchar {
	Lot,
	StarsTopup,
};

using StartOnchainCraftDeposit = Fn<void(
	not_null<GenericBox*> receiver,
	Fn<bool(std::shared_ptr<Data::UniqueGift>)> settled)>;
using PrepareWalletCraftDeposit = Fn<void(
	not_null<GenericBox*> receiver,
	Wallet::KeyAuthorization authorization,
	Fn<bool(std::shared_ptr<Data::UniqueGift>)> settled)>;

[[nodiscard]] OnchainBuyRefusal LookupOnchainBuyRefusal(
	not_null<Main::Session*> session,
	const Data::UniqueGift &gift);
[[nodiscard]] QString OnchainBuyRefusalText(OnchainBuyRefusal refusal);
[[nodiscard]] bool CanBuyOnchainLotForOthers(const Data::UniqueGift &gift);
[[nodiscard]] bool CanBuyOnchainGift(
	not_null<PeerData*> recipient,
	const Data::UniqueGift &gift,
	OnchainBuyKind kind = OnchainBuyKind::Lot);

void ShowBuyOnchainGiftBox(
	std::shared_ptr<ChatHelpers::Show> show,
	std::shared_ptr<Data::UniqueGift> gift,
	not_null<PeerData*> to,
	base::weak_ptr<OnchainBuyMemory> memory,
	Fn<void()> bought,
	OnchainBuyKind kind = OnchainBuyKind::Lot,
	Fn<bool(StartOnchainCraftDeposit)> craft = nullptr,
	Fn<void()> sent = nullptr);
void AddBuyWithGramsLink(
	not_null<GenericBox*> box,
	std::shared_ptr<ChatHelpers::Show> show,
	std::shared_ptr<Data::UniqueGift> gift,
	not_null<PeerData*> to,
	Fn<void()> bought);
[[nodiscard]] PrepareWalletCraftDeposit MakeWalletCraftDeposit(
	std::shared_ptr<ChatHelpers::Show> show,
	std::shared_ptr<Data::UniqueGift> gift,
	QString address);

} // namespace Ui
