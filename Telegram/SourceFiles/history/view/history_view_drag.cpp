/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/history_view_drag.h"

#include "data/data_media_types.h"
#include "data/data_photo.h"
#include "data/data_photo_media.h"
#include "history/history_item.h"

#include <QtCore/QMimeData>

namespace HistoryView {

PhotoDragData PreparePhotoDragData(not_null<PhotoData*> photo) {
	if (photo->isNull()) {
		return {};
	}
	const auto media = photo->activeMediaView();
	constexpr auto kSize = Data::PhotoSize::Large;
	const auto animated = media
		&& !media->videoContent(kSize).isEmpty();
	if (!media || !media->loaded() || animated) {
		return {};
	}
	auto result = PhotoDragData();
	if (const auto image = media->image(kSize)) {
		result.image = image->original();
	}
	result.bytes = media->imageBytes(kSize);
	return result;
}

bool FillDragMimeWithMessageText(
		not_null<QMimeData*> mime,
		not_null<HistoryItem*> item) {
	if (item->media() && !item->media()->webpage()) {
		return false;
	}
	const auto unavailable = item->computeUnavailableReason();
	const auto text = unavailable.isEmpty()
		? item->originalText().text
		: unavailable;
	if (text.isEmpty()) {
		return false;
	}
	mime->setData(u"application/x-telegram-input-field"_q, text.toUtf8());
	return true;
}

void FillDragMimeWithPhoto(not_null<QMimeData*> mime, PhotoDragData &&data) {
	if (data.image.isNull()) {
		return;
	}
	mime->setImageData(std::move(data.image));
	if (!data.bytes.isEmpty()) {
		mime->setData(u"image/jpeg"_q, std::move(data.bytes));
		mime->setData(u"application/x-td-use-jpeg"_q, "1");
	}
}

} // namespace HistoryView
