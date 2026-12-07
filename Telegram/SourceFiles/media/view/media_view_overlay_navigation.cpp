/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "media/view/media_view_overlay_widget.h"

namespace Media::View {

std::optional<OverlayWidget::Entity> OverlayWidget::nextSharedMediaEntity(
		int delta) const {
	Expects(_sharedMediaData.has_value());

	if (!_index) {
		return std::nullopt;
	}
	const auto size = _sharedMediaData->size();
	auto index = *_index + delta;
	if (index < 0 || index >= size) {
		return std::nullopt;
	}
	for (; index >= 0 && index < size; index += delta) {
		const auto entity = entityForSharedMedia(index);
		if (entity.valid()) {
			return entity;
		}
	}
	const auto skipped = (delta < 0)
		? _sharedMediaData->skippedBefore()
		: _sharedMediaData->skippedAfter();
	return (!skipped || *skipped > 0)
		? std::make_optional(Entity())
		: std::nullopt;
}

} // namespace Media::View
