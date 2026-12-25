/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "api/api_common.h"

#include <optional>

class DocumentData;
class HistoryItem;

namespace Data {
struct WebPageDraft;
} // namespace Data

namespace MTP {
class Error;
} // namespace MTP

namespace Api {

inline const auto kAlbumOrderFailed = u"ALBUM_ORDER_FAILED"_q;

const auto kDefaultEditMessagesErrors = {
	u"MESSAGE_ID_INVALID"_q,
	u"CHAT_ADMIN_REQUIRED"_q,
	u"MESSAGE_EDIT_TIME_EXPIRED"_q,
};

[[nodiscard]] MsgId EditMessageRequestId(not_null<HistoryItem*> item);

void RescheduleMessage(
	not_null<HistoryItem*> item,
	SendOptions options);

void EditMessageWithUploadedDocument(
	HistoryItem *item,
	RemoteFileInfo info,
	SendOptions options);

void EditMessageWithUploadedPhoto(
	HistoryItem *item,
	RemoteFileInfo info,
	SendOptions options);

mtpRequestId EditCaption(
	not_null<HistoryItem*> item,
	const TextWithEntities &caption,
	SendOptions options,
	Fn<void()> done,
	Fn<void(const QString &)> fail);

mtpRequestId EditAlbumMedia(
	not_null<HistoryItem*> item,
	const TextWithEntities *caption,
	SendOptions options,
	MTPInputMedia media,
	Fn<void()> done,
	Fn<void(const QString &)> fail);

struct MediaEdit {
	bool spoilered = false;
	VideoCoverEdit videoCover;
	std::shared_ptr<AlbumOrder> albumOrder;
	DocumentData *replacementGif = nullptr;
};

mtpRequestId EditTextMessage(
	not_null<HistoryItem*> item,
	const TextWithEntities &caption,
	Data::WebPageDraft webpage,
	SendOptions options,
	Fn<void(mtpRequestId requestId)> done,
	Fn<void(const QString &error, mtpRequestId requestId)> fail,
	MediaEdit edit = {});
mtpRequestId EditRichMessage(
	not_null<HistoryItem*> item,
	Fn<std::optional<MTPInputRichMessage>()> richMessage,
	SendOptions options,
	Fn<void(mtpRequestId requestId)> done,
	Fn<void(const QString &error, mtpRequestId requestId)> fail);

void EditTodoList(
	not_null<HistoryItem*> item,
	const TodoListData &data,
	SendOptions options,
	Fn<void(mtpRequestId requestId)> done,
	Fn<void(const QString &error, mtpRequestId requestId)> fail);

} // namespace Api
