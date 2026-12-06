/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/history_view_timed_video.h"

#include "data/data_document.h"
#include "data/data_media_types.h"
#include "data/data_session.h"
#include "history/history.h"
#include "history/history_item.h"
#include "main/main_session.h"
#include "window/window_session_controller.h"

namespace HistoryView {

void OpenTimedVideo(
		not_null<Window::SessionController*> controller,
		FullMsgId itemId,
		bool showDrawButton,
		TimeId timestamp) {
	const auto item = controller->session().data().message(itemId);
	if (!item
		|| item->isMediaSensitive()
		|| !item->computeUnavailableReason().isEmpty()) {
		return;
	}
	const auto media = item->media();
	const auto document = media ? media->document() : nullptr;
	if (!document || !document->isVideoFile()) {
		return;
	}
	controller->openDocument(
		document,
		true,
		{
			.id = itemId,
			.topicRootId = (item->history()->peer->isForum()
				? item->topicRootId()
				: MsgId()),
			.showDrawButton = showDrawButton,
		},
		nullptr,
		timestamp);
}

} // namespace HistoryView
