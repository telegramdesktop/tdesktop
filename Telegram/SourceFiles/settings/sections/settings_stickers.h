/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "settings/settings_type.h"

namespace Settings {
namespace Builder {
class SectionBuilder;
} // namespace Builder

void AddChatEmojiSettings(Builder::SectionBuilder &builder);

[[nodiscard]] Type StickersId();
[[nodiscard]] Type EmojiPacksId();
[[nodiscard]] Type TrendingStickersId();
[[nodiscard]] Type ArchivedStickersId();
[[nodiscard]] Type ArchivedEmojiPacksId();

} // namespace Settings
