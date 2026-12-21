/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "data/data_file_origin.h"

#include <QtCore/QString>

#include <vector>

class History;
class HistoryItem;
class PhotoData;
class DocumentData;
struct FilePrepareResult;
struct SendingAlbum;

namespace Main {
class Session;
} // namespace Main

namespace Api {

struct MessageToSend;
struct SendAction;
struct MusicSelectionItem {
	not_null<DocumentData*> document;
	Data::FileOrigin origin;
};

[[nodiscard]] bool IsEphemeralCommandMedia(const MessageToSend &message);
void SendSecretText(
	const MessageToSend &message,
	Fn<void(bool)> finished);

void SendSecretTextWithId(
	const MessageToSend &message,
	Fn<void(MsgId)> finished);

void SendExistingDocument(
	MessageToSend &&message,
	not_null<DocumentData*> document,
	std::optional<MsgId> localMessageId = std::nullopt,
	Fn<void(MsgId)> created = nullptr);

void ForwardSavedMusic(
	SendAction action,
	not_null<HistoryItem*> item,
	Fn<void(bool)> done);

void SendMusicSelection(
	MessageToSend &&message,
	std::vector<MusicSelectionItem> items,
	Fn<void()> done = nullptr);

void SendExistingPhoto(
	MessageToSend &&message,
	not_null<PhotoData*> photo,
	std::optional<MsgId> localMessageId = std::nullopt);

bool SendDice(MessageToSend &message);

// We can't create Data::LocationPoint() and use it
// for a local sending message, because we can't request
// map thumbnail in messages history without access hash.
void SendLocation(SendAction action, float64 lat, float64 lon);

void FillMessagePostFlags(
	const SendAction &action,
	not_null<PeerData*> peer,
	MessageFlags &flags);

[[nodiscard]] MTPmessages_SendMedia::Flags PrepareSendMedia(
	not_null<Main::Session*> session,
	SendAction &action,
	int &starsPaid);

[[nodiscard]] TextWithEntities PrepareConfirmedFileCaption(
	not_null<History*> history,
	const TextWithTags &caption);

void SendConfirmedFile(
	not_null<Main::Session*> session,
	const std::shared_ptr<FilePrepareResult> &file);

void FailAlbumUpload(
	not_null<Main::Session*> session,
	not_null<SendingAlbum*> album,
	const QString &error);

} // namespace Api
