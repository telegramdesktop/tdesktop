/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "media/view/media_view_overlay_widget.h"

#include "data/data_document.h"
#include "data/data_photo.h"
#include "history/history_item.h"
#include "main/main_session.h"

namespace Media::View {

ShownMediaState OverlayWidget::shownMedia() const {
	return _shownMedia.current();
}

rpl::producer<ShownMediaState> OverlayWidget::shownMediaChanges() const {
	return _shownMedia.changes();
}

void OverlayWidget::pipClosing() {
	if (_pip) {
		_pipShown = ShownMedia();
		_shownMedia = computeShownMedia();
	}
}

ShownMediaState OverlayWidget::computeShownMedia() const {
	auto result = ShownMediaState();
	if (_session && _message && (_photo || _document)) {
		result.window = ShownMedia{
			.sessionUniqueId = _session->uniqueId(),
			.itemId = _message->fullId(),
			.photoId = _photo ? _photo->id : PhotoId(),
			.documentId = _document ? _document->id : DocumentId(),
		};
	}
	if (_pip) {
		result.pip = _pipShown;
	}
	return result;
}

} // namespace Media::View
