/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "data/stickers/data_stickers_settings.h"

#include "core/application.h"
#include "core/core_settings.h"

namespace Data {
namespace {

constexpr auto kStickerSuggestions = "sticker-suggestions"_cs;
constexpr auto kDynamicPackOrder = "dynamic-pack-order"_cs;

} // namespace

StickerSuggestions GetStickerSuggestions() {
	auto &settings = Core::App().settings();
	const auto fallback = settings.suggestStickersByEmoji()
		? StickerSuggestions::All
		: StickerSuggestions::MySets;
	switch (settings.readPref<int>(kStickerSuggestions, int(fallback))) {
	case int(StickerSuggestions::All): return StickerSuggestions::All;
	case int(StickerSuggestions::MySets): return StickerSuggestions::MySets;
	case int(StickerSuggestions::None): return StickerSuggestions::None;
	}
	return fallback;
}

rpl::producer<StickerSuggestions> StickerSuggestionsValue() {
	return rpl::single(GetStickerSuggestions()) | rpl::then(
		Core::App().settings().saveDelayedRequests() | rpl::map([] {
			return GetStickerSuggestions();
		})
	) | rpl::distinct_until_changed();
}

void SetStickerSuggestions(StickerSuggestions value) {
	auto &settings = Core::App().settings();
	settings.setSuggestStickersByEmoji(value == StickerSuggestions::All);
	settings.writePref<int>(kStickerSuggestions, int(value));
}

bool DynamicPackOrder() {
	return Core::App().settings().readPref<bool>(kDynamicPackOrder, true);
}

rpl::producer<bool> DynamicPackOrderValue() {
	return rpl::single(DynamicPackOrder()) | rpl::then(
		Core::App().settings().saveDelayedRequests() | rpl::map([] {
			return DynamicPackOrder();
		})
	) | rpl::distinct_until_changed();
}

void SetDynamicPackOrder(bool enabled) {
	Core::App().settings().writePref<bool>(kDynamicPackOrder, enabled);
}

} // namespace Data
