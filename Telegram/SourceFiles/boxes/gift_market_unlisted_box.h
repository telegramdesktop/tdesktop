/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "data/data_star_gift.h"

namespace Window {
class SessionController;
} // namespace Window

namespace Ui {

[[nodiscard]] rpl::lifetime ShowUnlistedGiftsBox(
	not_null<Window::SessionController*> window,
	std::vector<Data::UnlistedGiftsFilter> filters,
	Fn<void(
		const Data::UniqueGift&,
		Data::GiftAttributeId,
		QString)> filterByAttribute);

} // namespace Ui
