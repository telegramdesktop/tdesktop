/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "data/stickers/data_stickers.h"

#include <QtGui/QImage>

class DocumentData;

namespace ChatHelpers {
class Show;
} // namespace ChatHelpers

namespace Ui {
class GenericBox;
} // namespace Ui

namespace Api {

struct PreparedSticker {
	QByteArray bytes;
	QSize dimensions;
	QString emoji;
	QImage preview;
	crl::time videoDuration = 0;
};

void OpenPrepareStickerFlow(
	std::shared_ptr<ChatHelpers::Show> show,
	Data::StickersType type,
	Fn<void(PreparedSticker)> prepared);
void OpenPrepareStickerFlow(
	std::shared_ptr<ChatHelpers::Show> show,
	Data::StickersType type,
	QImage image,
	Fn<void(PreparedSticker)> prepared);
[[nodiscard]] bool OpenPrepareStickerFlow(
	std::shared_ptr<ChatHelpers::Show> show,
	Data::StickersType type,
	QString path,
	Fn<void(PreparedSticker)> prepared);

void OpenCreateStickerFlow(
	std::shared_ptr<ChatHelpers::Show> show,
	StickerSetIdentifier set,
	Fn<void(MTPmessages_StickerSet)> done = nullptr);

void CreateStickerFromImage(
	std::shared_ptr<ChatHelpers::Show> show,
	QImage image);

void OpenCreateEmojiFlow(
	std::shared_ptr<ChatHelpers::Show> show,
	StickerSetIdentifier set,
	Fn<void(MTPmessages_StickerSet)> done = nullptr);

[[nodiscard]] bool AdaptStickerToEmoji(
	std::shared_ptr<ChatHelpers::Show> show,
	StickerSetIdentifier set,
	not_null<DocumentData*> document,
	Fn<void(MTPmessages_StickerSet)> done = nullptr);

[[nodiscard]] bool AdaptGifToSet(
	std::shared_ptr<ChatHelpers::Show> show,
	StickerSetIdentifier set,
	not_null<DocumentData*> document,
	Data::StickersType type,
	Fn<void(MTPmessages_StickerSet)> done = nullptr);

} // namespace Api
