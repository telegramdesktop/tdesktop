/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "data/data_peer_id.h"
#include "secret_chats/secret_chats_encryption.h"
#include "secret_scheme.h"

class PhotoData;
class DocumentData;
struct FilePrepareResult;
struct TextWithTags;

namespace Main {
class Session;
} // namespace Main

namespace SecretChats {

struct EnvelopeFile;

struct MaterializedMedia {
	PhotoData *photo = nullptr;
	DocumentData *document = nullptr;
	QString caption;
};

[[nodiscard]] std::optional<MaterializedMedia> MaterializeMedia(
	not_null<Main::Session*> session,
	const EnvelopeFile &file,
	const SecretApi::MTPDecryptedMessageMedia &media,
	TimeId date,
	SecretChatId chatId);

[[nodiscard]] bool CoveredMedia(
	const SecretApi::MTPDecryptedMessageMedia &media,
	int32 ttl);

// Covered media, voice, round and video start their TTL on open or play.
[[nodiscard]] bool CountdownOnOpen(
	const SecretApi::MTPDecryptedMessageMedia &media,
	int32 ttl);

[[nodiscard]] bool MediaIsPhoto(
	const SecretApi::MTPDecryptedMessageMedia &media);

[[nodiscard]] QByteArray SerializeMedia(
	const SecretApi::MTPDecryptedMessageMedia &media);

[[nodiscard]] QByteArray MediaThumbBytes(
	const SecretApi::MTPDecryptedMessageMedia &media);

[[nodiscard]] std::optional<SecretApi::MTPDecryptedMessageMedia> ParseMedia(
	const QByteArray &serialized);

[[nodiscard]] auto BuildOutgoingMedia(
	const FilePrepareResult &prepared,
	const FileSecret &secret,
	const QString &caption)
-> std::optional<SecretApi::MTPDecryptedMessageMedia>;

[[nodiscard]] auto BuildExternalDocument(const MTPDocument &document)
-> std::optional<SecretApi::MTPDecryptedMessageMedia>;

[[nodiscard]] auto BuildExternalDocument(not_null<DocumentData*> document)
-> std::optional<SecretApi::MTPDecryptedMessageMedia>;

[[nodiscard]] std::shared_ptr<FilePrepareResult> PrepareExistingDocument(
	not_null<DocumentData*> document,
	const QByteArray &content,
	TextWithTags caption);

bool RegisterFileSecret(
	not_null<Main::Session*> session,
	uint64 fileId,
	const SecretApi::MTPDecryptedMessageMedia &media,
	SecretChatId chatId);

} // namespace SecretChats
