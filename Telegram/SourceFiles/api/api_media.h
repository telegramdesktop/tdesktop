/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "data/data_document_shapes.h"

class DocumentData;
class HistoryItem;

namespace Media::Encode {
struct VideoSource;
} // namespace Media::Encode

namespace Api {

struct RemoteFileInfo;

struct RoundVideoSource {
	std::shared_ptr<::Media::Encode::VideoSource> trim;
	std::vector<Data::VideoMessageShapeChange> shapes;
};

MTPInputMedia PrepareUploadedPhoto(
	not_null<HistoryItem*> item,
	RemoteFileInfo info);

MTPInputMedia PrepareUploadedDocument(
	not_null<HistoryItem*> item,
	RemoteFileInfo info);

[[nodiscard]] MTPInputMedia PrepareExistingDocument(
	not_null<DocumentData*> document,
	bool spoiler);

bool HasAttachedStickers(MTPInputMedia media);

} // namespace Api
