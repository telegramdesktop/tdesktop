/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "editor/editor_message_media.h"

#include "data/data_document.h"
#include "data/data_document_media.h"
#include "data/data_file_origin.h"
#include "data/data_media_types.h"
#include "data/data_photo.h"
#include "data/data_photo_media.h"
#include "data/data_session.h"
#include "editor/editor_message_source.h"
#include "history/history_item.h"
#include "main/main_session.h"
#include "media/media_video_encode.h"
#include "storage/file_download.h"
#include "storage/storage_account.h"
#include "ui/image/image.h"

namespace Editor {

bool CanImportMessageMedia(
		not_null<HistoryItem*> item,
		bool video,
		bool audio) {
	const auto media = item->media();
	if (!media
		|| media->webpage()
		|| item->isEphemeral()
		|| MessageForbidsRender(item)) {
		return false;
	} else if (media->photo()) {
		return true;
	}
	const auto document = media->document();
	if (!document
		|| document->sticker()
		|| document->forbidsFileSave()
		|| document->size > Media::Encode::MaxTranscodeSourceSize()) {
		return false;
	} else if (document->isVideoFile()
		|| document->isVideoMessage()
		|| document->isGifv()) {
		return video;
	} else if (document->isAudioFile() || document->isVoiceMessage()) {
		return audio;
	}
	return document->isImage();
}

void ReadMessageMedia(
		not_null<HistoryItem*> item,
		rpl::lifetime &lifetime,
		Fn<void(Storage::PhotoEditorMedia&&)> done) {
	const auto origin = item->fullId();
	if (const auto photo = item->media()->photo()) {
		const auto view = photo->createMediaView();
		const auto size = Data::PhotoSize::Large;
		view->wanted(size, origin);
		rpl::single(not_null(photo)) | rpl::then(
			photo->owner().photoLoadProgress()
		) | rpl::filter([=](not_null<PhotoData*> changed) {
			return changed == photo
				&& (view->image(size)
					|| photo->failed(size)
					|| photo->cancelled());
		}) | rpl::take(1) | rpl::on_next([=] {
			const auto image = view->image(size);
			done({ .image = image ? image->original() : QImage() });
		}, lifetime);
	} else if (const auto document = item->media()->document()) {
		ReadDocumentMedia(document, origin, lifetime, std::move(done));
	}
}

void ReadDocumentMedia(
		not_null<DocumentData*> document,
		Data::FileOrigin origin,
		rpl::lifetime &lifetime,
		Fn<void(Storage::PhotoEditorMedia&&)> done) {
	const auto view = document->createMediaView();
	if (!view->loaded(true) && !document->loading()) {
		const auto path = (document->size > Storage::kMaxFileInMemory)
			? DocumentFileNameForSave(
				document,
				false,
				QString(),
				QDir(document->session().local().tempDirectory()))
			: QString();
		document->save(origin, path);
	}
	rpl::single(not_null(document)) | rpl::then(
		document->owner().documentLoadProgress()
	) | rpl::filter([=](not_null<DocumentData*> changed) {
		return changed == document
			&& (view->loaded()
				|| !document->loading());
	}) | rpl::take(1) | rpl::on_next([=] {
		const auto path = document->filepath();
		Storage::ReadPhotoEditorMediaAsync(
			path,
			path.isEmpty() ? view->bytes() : QByteArray(),
			done,
			Media::Encode::MaxTranscodeSourceSize());
	}, lifetime);
}

} // namespace Editor
