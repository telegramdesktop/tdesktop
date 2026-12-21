/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "data/data_star_gift.h"

namespace ChatHelpers {
class Show;
} // namespace ChatHelpers

namespace Data {
struct UniqueGift;
} // namespace Data

namespace Main {
class Session;
} // namespace Main

namespace Window {
class SessionController;
} // namespace Window

namespace Ui {

class GenericBox;
class Show;

struct GiftForCraftEntry {
	std::shared_ptr<Data::UniqueGift> unique;
	Data::SavedStarGiftId manageId;
};

void ShowGiftCraftInfoBox(
	not_null<Window::SessionController*> controller,
	std::shared_ptr<Data::UniqueGift> gift,
	Data::SavedStarGiftId savedId,
	QString walletNftAddress = QString());

[[nodiscard]] Fn<void()> WalletGiftCraftLauncher(
	not_null<GenericBox*> box,
	std::shared_ptr<ChatHelpers::Show> show,
	std::shared_ptr<Data::UniqueGift> gift);

void ShowTestGiftCraftBox(
	not_null<Window::SessionController*> controller,
	std::vector<GiftForCraftEntry> gifts);

[[nodiscard]] bool ShowCraftLaterError(
	std::shared_ptr<Show> show,
	std::shared_ptr<Data::UniqueGift> gift);

void ShowCraftLaterError(
	std::shared_ptr<Show> show,
	TimeId when);

[[nodiscard]] bool ShowCraftAddressError(
	std::shared_ptr<Show> show,
	not_null<Main::Session*> session,
	std::shared_ptr<Data::UniqueGift> gift);

} // namespace Ui
