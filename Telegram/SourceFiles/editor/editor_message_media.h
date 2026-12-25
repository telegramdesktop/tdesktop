/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "data/data_file_origin.h"
#include "storage/storage_media_prepare.h"

class DocumentData;
class HistoryItem;

namespace Editor {

[[nodiscard]] bool CanImportMessageMedia(
	not_null<HistoryItem*> item,
	bool video,
	bool audio);
void ReadMessageMedia(
	not_null<HistoryItem*> item,
	rpl::lifetime &lifetime,
	Fn<void(Storage::PhotoEditorMedia&&)> done);

void ReadDocumentMedia(
	not_null<DocumentData*> document,
	Data::FileOrigin origin,
	rpl::lifetime &lifetime,
	Fn<void(Storage::PhotoEditorMedia&&)> done);

} // namespace Editor
