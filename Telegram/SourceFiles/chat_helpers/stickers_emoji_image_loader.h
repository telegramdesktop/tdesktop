/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include <crl/crl_object_on_queue.h>
#include "ui/emoji_config.h"

namespace Stickers {

class EmojiImageLoader {
public:
	using UniversalImages = Ui::Emoji::UniversalImages;

	explicit EmojiImageLoader(crl::weak_on_queue<EmojiImageLoader> weak);

	// Images are loaded on the first prepare(), and the used callback is
	// called on the loader queue after each prepare() that used them.
	void init(
		std::shared_ptr<UniversalImages> images,
		Fn<void()> used);

	[[nodiscard]] QImage prepare(EmojiPtr emoji) const;
	[[nodiscard]] QImage prepareWithoutOutline(EmojiPtr emoji) const;
	void switchTo(std::shared_ptr<UniversalImages> images);
	std::shared_ptr<UniversalImages> releaseImages();

private:
	crl::weak_on_queue<EmojiImageLoader> _weak;
	std::shared_ptr<UniversalImages> _images;
	Fn<void()> _used;

};

} // namespace Stickers
