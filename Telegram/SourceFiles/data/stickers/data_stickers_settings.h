/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

namespace Data {

enum class StickerSuggestions {
	All,
	MySets,
	None,
};

[[nodiscard]] StickerSuggestions GetStickerSuggestions();
[[nodiscard]] rpl::producer<StickerSuggestions> StickerSuggestionsValue();
void SetStickerSuggestions(StickerSuggestions value);

[[nodiscard]] bool DynamicPackOrder();
[[nodiscard]] rpl::producer<bool> DynamicPackOrderValue();
void SetDynamicPackOrder(bool enabled);

} // namespace Data
