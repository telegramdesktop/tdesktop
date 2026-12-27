/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "data/data_zen_mode.h"

#include "core/application.h"
#include "core/core_settings.h"
#include "data/data_document.h"
#include "data/data_media_types.h"
#include "data/data_photo.h"
#include "data/data_web_page.h"
#include "history/history_item.h"

namespace Data {
namespace {

[[nodiscard]] bool HidesMedia(not_null<const Media*> media) {
	if (media->webpage()) {
		return false;
	} else if (media->storyId()) {
		return !media->storyMention()
			&& !media->storyUnsupported()
			&& ZenModeHides(ZenModeFlag::Stories);
	} else if (const auto invoice = media->invoice()) {
		return ranges::any_of(invoice->extendedMedia, [](const auto &media) {
			return HidesMedia(media.get());
		});
	} else if (const auto document = media->document()) {
		return ZenModeHides(not_null<const DocumentData*>(document));
	} else if (const auto photo = media->photo()) {
		return ZenModeHides(not_null<const PhotoData*>(photo));
	}
	return false;
}

} // namespace

bool ZenModeHides(ZenModeFlag flag) {
	return (Core::App().settings().zenModeHidden() & flag);
}

bool ZenModeHides(not_null<const DocumentData*> document) {
	return document->sticker()
		? ZenModeHides(ZenModeFlag::Stickers)
		: (document->isVideoFile() || document->isVideoMessage())
		? ZenModeHides(ZenModeFlag::Videos)
		: document->isAnimation()
		? ZenModeHides(ZenModeFlag::Gifs)
		: false;
}

bool ZenModeHides(not_null<const PhotoData*> photo) {
	return !photo->extendedMediaPreview()
		&& ZenModeHides(ZenModeFlag::Photos);
}

bool ZenModeHides(not_null<const WebPageData*> page) {
	const auto hides = [](const auto &item) {
		return ZenModeHides(not_null(item));
	};
	return ranges::any_of(page->collage.items, [&](const auto &item) {
		return v::match(item, hides);
	}) || (page->document
		? hides(page->document)
		: (page->photo && hides(page->photo)));
}

bool ZenModeHides(not_null<const HistoryItem*> item) {
	const auto media = item->media();
	return media && HidesMedia(media);
}

} // namespace Data
