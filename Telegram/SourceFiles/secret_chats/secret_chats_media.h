/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "secret_scheme.h"

class PhotoData;
class DocumentData;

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
	TimeId date);

[[nodiscard]] QByteArray SerializeMedia(
	const SecretApi::MTPDecryptedMessageMedia &media);

[[nodiscard]] std::optional<SecretApi::MTPDecryptedMessageMedia> ParseMedia(
	const QByteArray &serialized);

} // namespace SecretChats
