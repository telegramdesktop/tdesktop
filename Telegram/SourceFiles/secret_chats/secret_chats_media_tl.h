/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "scheme.h"
#include "secret_scheme.h"

#include <optional>

namespace SecretChats {

constexpr auto kMaxMediaCaptionLength = 4096;
constexpr auto kMaxViaBotNameLength = 32;

[[nodiscard]] QString BoundedMediaCaption(const QString &caption);
[[nodiscard]] QString ReadViaBotName(const QByteArray &name);

struct FileFields {
	QByteArray thumb;
	int32 thumbW = 0;
	int32 thumbH = 0;
	QString mime;
	int64 size = 0;
	QByteArray key;
	QByteArray iv;
	QVector<MTPDocumentAttribute> attributes;
	QString caption;
	int32 photoW = 0;
	int32 photoH = 0;
	bool photo = false;
};

[[nodiscard]] MTPDocumentAttribute ConvertVideo(
	int32 duration,
	int32 w,
	int32 h,
	bool round);

[[nodiscard]] MTPDocumentAttribute ConvertAudio(
	bool voice,
	int32 duration,
	const QString &title,
	const QString &performer,
	const QByteArray &waveform);

[[nodiscard]] QVector<MTPDocumentAttribute> ConvertAttributes(
	const QVector<SecretApi::MTPDocumentAttribute> &list);

[[nodiscard]] std::optional<FileFields> ReadFileFields(
	const SecretApi::MTPDecryptedMessageMedia &media);

[[nodiscard]] QByteArray SerializeMedia(
	const SecretApi::MTPDecryptedMessageMedia &media,
	const QByteArray &localFileReference = {});
[[nodiscard]] std::optional<SecretApi::MTPDecryptedMessageMedia> ParseMedia(
	const QByteArray &serialized,
	QByteArray *localFileReference = nullptr);
[[nodiscard]] bool MediaNeedsFile(const QByteArray &serialized);
[[nodiscard]] bool CoveredMedia(const QByteArray &serialized, int32 ttl);
[[nodiscard]] bool CountdownOnOpen(const QByteArray &serialized, int32 ttl);

} // namespace SecretChats
