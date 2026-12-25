/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "api/api_media.h"

#include "api/api_common.h"
#include "data/stickers/data_stickers_set.h"
#include "data/data_document.h"
#include "history/history_item.h"

namespace Api {
namespace {

MTPVector<MTPDocumentAttribute> ComposeSendingDocumentAttributes(
		not_null<DocumentData*> document) {
	const auto filenameAttribute = MTP_documentAttributeFilename(
		MTP_string(document->filename()));
	const auto dimensions = document->dimensions;
	const auto animated = (document->type == AnimatedDocument);
	auto attributes = QVector<MTPDocumentAttribute>(1, filenameAttribute);
	if (dimensions.width() > 0 && dimensions.height() > 0) {
		if (document->hasDuration() && !document->hasMimeType(u"image/gif"_q)) {
			auto flags = MTPDdocumentAttributeVideo::Flags(0);
			using VideoFlag = MTPDdocumentAttributeVideo::Flag;
			if (document->isVideoMessage()) {
				flags |= VideoFlag::f_round_message;
			}
			if (document->supportsStreaming()) {
				flags |= VideoFlag::f_supports_streaming;
			}
			if (!animated && document->isSilentVideo()) {
				flags |= VideoFlag::f_nosound;
			}
			const auto video = document->video();
			const auto startTs = video ? video->startTs : crl::time(0);
			if (startTs > 0) {
				flags |= VideoFlag::f_video_start_ts;
			}
			const auto round = document->round();
			const auto metadata = round
				? Data::SerializeVideoMessageShapes(round->events)
				: std::nullopt;
			if (metadata) {
				flags |= VideoFlag::f_display_metadata;
			}
			attributes.push_back(MTP_documentAttributeVideo(
				MTP_flags(flags),
				MTP_double(document->duration() / 1000.),
				MTP_int(dimensions.width()),
				MTP_int(dimensions.height()),
				MTPint(), // preload_prefix_size
				MTP_double(startTs / 1000.), // video_start_ts
				MTPstring(), // video_codec
				metadata.value_or(MTPVideoMessageDisplayMetadata())));
		} else {
			attributes.push_back(MTP_documentAttributeImageSize(
				MTP_int(dimensions.width()),
				MTP_int(dimensions.height())));
		}
	}
	if (animated) {
		attributes.push_back(MTP_documentAttributeAnimated());
	} else if (document->type == StickerDocument && document->sticker()) {
		attributes.push_back(MTP_documentAttributeSticker(
			MTP_flags(0),
			MTP_string(document->sticker()->alt),
			Data::InputStickerSet(document->sticker()->set),
			MTPMaskCoords()));
	} else if (const auto song = document->song()) {
		const auto flags = MTPDdocumentAttributeAudio::Flag::f_title
			| MTPDdocumentAttributeAudio::Flag::f_performer;
		attributes.push_back(MTP_documentAttributeAudio(
			MTP_flags(flags),
			MTP_int(document->duration() / 1000),
			MTP_string(song->title),
			MTP_string(song->performer),
			MTPstring()));
	} else if (const auto voice = document->voice()) {
		using Flag = MTPDdocumentAttributeAudio::Flag;
		const auto &waveform = voice->waveform;
		const auto hasWaveform = !waveform.isEmpty() && waveform.at(0) >= 0;
		const auto flags = Flag::f_voice
			| (hasWaveform ? Flag::f_waveform : Flag());
		attributes.push_back(MTP_documentAttributeAudio(
			MTP_flags(flags),
			MTP_int(document->duration() / 1000),
			MTPstring(),
			MTPstring(),
			(hasWaveform
				? MTP_bytes(documentWaveformEncode5bit(waveform))
				: MTP_bytes())));
	}
	return MTP_vector<MTPDocumentAttribute>(attributes);
}

} // namespace

MTPInputMedia PrepareUploadedPhoto(
		not_null<HistoryItem*> item,
		RemoteFileInfo info) {
	using Flag = MTPDinputMediaUploadedPhoto::Flag;
	const auto spoiler = item->media() && item->media()->hasSpoiler();
	const auto ttlSeconds = item->media()
		? item->media()->ttlSeconds()
		: 0;
	const auto flags = (spoiler ? Flag::f_spoiler : Flag())
		| (info.attachedStickers.empty() ? Flag() : Flag::f_stickers)
		| (ttlSeconds ? Flag::f_ttl_seconds : Flag());
	return MTP_inputMediaUploadedPhoto(
		MTP_flags(flags),
		info.file,
		MTP_vector<MTPInputDocument>(
			ranges::to<QVector<MTPInputDocument>>(info.attachedStickers)),
		MTP_int(ttlSeconds),
		MTPInputDocument()); // video
}

MTPInputMedia PrepareUploadedDocument(
		not_null<HistoryItem*> item,
		RemoteFileInfo info) {
	if (!item || !item->media() || !item->media()->document()) {
		return MTP_inputMediaEmpty();
	}
	using Flag = MTPDinputMediaUploadedDocument::Flag;
	const auto document = item->media()->document();
	const auto spoiler = item->media() && item->media()->hasSpoiler();
	const auto ttlSeconds = item->media()
		? item->media()->ttlSeconds()
		: 0;
	const auto animated = (document->type == AnimatedDocument);
	const auto silent = !animated
		&& (item->groupId() || document->isSilentVideo());
	const auto flags = (spoiler ? Flag::f_spoiler : Flag())
		| (info.thumb ? Flag::f_thumb : Flag())
		| (silent ? Flag::f_nosound_video : Flag())
		| (info.forceFile ? Flag::f_force_file : Flag())
		| (info.attachedStickers.empty() ? Flag() : Flag::f_stickers)
		| (ttlSeconds ? Flag::f_ttl_seconds : Flag())
		| (info.videoCover ? Flag::f_video_cover : Flag());
	return MTP_inputMediaUploadedDocument(
		MTP_flags(flags),
		info.file,
		info.thumb.value_or(MTPInputFile()),
		MTP_string(document->mimeString()),
		ComposeSendingDocumentAttributes(document),
		MTP_vector<MTPInputDocument>(
			ranges::to<QVector<MTPInputDocument>>(info.attachedStickers)),
		info.videoCover.value_or(MTPInputPhoto()),
		MTP_int(0), // video_timestamp
		MTP_int(ttlSeconds));
}

MTPInputMedia PrepareExistingDocument(
		not_null<DocumentData*> document,
		bool spoiler) {
	using Flag = MTPDinputMediaDocument::Flag;
	return MTP_inputMediaDocument(
		MTP_flags(spoiler ? Flag::f_spoiler : Flag()),
		document->mtpInput(),
		MTPInputPhoto(), // video_cover
		MTPint(), // video_timestamp
		MTPint(), // ttl_seconds
		MTPstring()); // query
}

bool HasAttachedStickers(MTPInputMedia media) {
	return media.match([&](const MTPDinputMediaUploadedPhoto &photo) -> bool {
		return (photo.vflags().v
			& MTPDinputMediaUploadedPhoto::Flag::f_stickers);
	}, [&](const MTPDinputMediaUploadedDocument &document) -> bool {
		return (document.vflags().v
			& MTPDinputMediaUploadedDocument::Flag::f_stickers);
	}, [](const auto &d) {
		return false;
	});
}

} // namespace Api
