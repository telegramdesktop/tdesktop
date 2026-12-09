/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "api/api_stickers_creator.h"

class StickerSetCover final : public base::has_weak_ptr {
public:
	StickerSetCover(
		std::shared_ptr<ChatHelpers::Show> show,
		StickerSetIdentifier set,
		Fn<void(const MTPmessages_StickerSet &)> done);

	void chooseImage();
	void useImage(const QImage &image);
	void selectDocument(DocumentId id);
	void useAnimated(const QByteArray &bytes);
	void useTgs(const QByteArray &bytes, QSize dimensions);

private:
	void save(const MTPInputDocument &thumb, std::optional<DocumentId> emoji);

	const std::shared_ptr<ChatHelpers::Show> _show;
	const StickerSetIdentifier _set;
	const Fn<void(const MTPmessages_StickerSet &)> _done;
	MTP::Sender _api;
	std::unique_ptr<Api::StickerUpload> _upload;
	mtpRequestId _request = 0;

};
