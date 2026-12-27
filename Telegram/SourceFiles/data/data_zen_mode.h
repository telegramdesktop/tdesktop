/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/flags.h"

class DocumentData;
class HistoryItem;
class PhotoData;
struct WebPageData;

namespace Data {

enum class ZenModeFlag : uchar {
	Stickers = 0x01,
	Emoji = 0x02,
	Photos = 0x04,
	Videos = 0x08,
	Gifs = 0x10,
	Stories = 0x20,
	EmojiButton = 0x40,
};
inline constexpr bool is_flag_type(ZenModeFlag) { return true; }
using ZenModeFlags = base::flags<ZenModeFlag>;

inline constexpr auto kZenModeAllFlags = ZenModeFlags::from_raw(0x7F);

[[nodiscard]] bool ZenModeHides(ZenModeFlag flag);
[[nodiscard]] bool ZenModeHides(not_null<const DocumentData*> document);
[[nodiscard]] bool ZenModeHides(not_null<const PhotoData*> photo);
[[nodiscard]] bool ZenModeHides(not_null<const WebPageData*> page);
[[nodiscard]] bool ZenModeHides(not_null<const HistoryItem*> item);

} // namespace Data
