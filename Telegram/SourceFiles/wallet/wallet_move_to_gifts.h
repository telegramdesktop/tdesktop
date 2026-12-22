/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

class DocumentData;

namespace ChatHelpers {
class Show;
} // namespace ChatHelpers

namespace Data {
struct UniqueGift;
} // namespace Data

namespace Main {
class SessionShow;
} // namespace Main

namespace Ui {
class VerticalLayout;
} // namespace Ui

namespace Wallet {

struct CollectibleTransfer;
struct KeyAuthorization;

enum class MoveToGiftsOutcome : uchar {
	Refused,
	Pending,
	Accepted,
};

[[nodiscard]] bool AddMoveToMyGiftsRow(
	not_null<Ui::VerticalLayout*> container,
	std::shared_ptr<Main::SessionShow> show,
	std::shared_ptr<const CollectibleTransfer> collectible,
	rpl::producer<bool> hidden);

[[nodiscard]] rpl::lifetime StartMoveToMyGifts(
	std::shared_ptr<Main::SessionShow> show,
	std::shared_ptr<const CollectibleTransfer> collectible,
	int64 maxFeeNano,
	KeyAuthorization authorization,
	Fn<void(MoveToGiftsOutcome)> done);

void ShowMovedToMyGiftsToast(
	std::shared_ptr<Main::SessionShow> show,
	not_null<DocumentData*> sticker);

void ShowAddressHeldGiftTransfer(
	std::shared_ptr<ChatHelpers::Show> show,
	std::shared_ptr<Data::UniqueGift> unique,
	Fn<void()> locked);

} // namespace Wallet
