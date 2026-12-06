/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "api/api_common.h"

class DocumentData;
class HistoryItem;

namespace Api {

struct AlbumAttachment {
	PhotoData *photo = nullptr;
	DocumentData *document = nullptr;
	PhotoData *cover = nullptr;
	TimeId timestamp = 0;
	int ttl = 0;
	bool spoiler = false;

	friend bool operator==(const AlbumAttachment &, const AlbumAttachment &)
		= default;
};

struct AlbumOrder {
	std::vector<FullMsgId> slots;
	std::vector<AlbumAttachment> attachments;
	std::vector<int> order;
	std::vector<DocumentData*> liveVideos;
	std::vector<AlbumAttachment> expected;
	bool stale = false;

	[[nodiscard]] bool changed() const;
};

[[nodiscard]] bool CanReorderAlbum(not_null<HistoryItem*> item);
[[nodiscard]] std::shared_ptr<AlbumOrder> CaptureAlbumOrder(
	not_null<HistoryItem*> item);

mtpRequestId ApplyAlbumOrder(
	not_null<HistoryItem*> item,
	const TextWithEntities &caption,
	SendOptions options,
	bool spoilered,
	VideoCoverEdit cover,
	std::shared_ptr<AlbumOrder> album,
	Fn<void(mtpRequestId)> done,
	Fn<void(const QString &, mtpRequestId)> fail);

} // namespace Api
