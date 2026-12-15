/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/basic_types.h"

#include <QtCore/QByteArray>
#include <QtCore/QString>

namespace Storage::details::SecretChatMasterFile {

inline constexpr auto kMagic = "TSCM";
inline constexpr auto kVersion = qint32(3);
inline constexpr auto kExplicitProtectionVersion = qint32(4);
inline constexpr auto kLegacyVersion = qint32(1);
inline constexpr auto kWrapOsKeystore = qint32(1);
inline constexpr auto kWrapPasscode = qint32(3);
inline constexpr auto kWrapLocalKey = qint32(4);
inline constexpr auto kKeySize = int64(32);
inline constexpr auto kSaltSize = int64(32);
inline constexpr auto kIvSize = int64(16);
inline constexpr auto kTagSize = int64(32);
inline constexpr auto kWrapperSize = int64(
	sizeof(qint32) + kSaltSize + kIvSize + kKeySize + kTagSize);
inline constexpr auto kWrapperPayloadSize = int64(
	kSaltSize + kIvSize + kKeySize + kTagSize);
inline constexpr auto kMaxWrappers = 3;
inline constexpr auto kMaxMasterFileSize = int64(1024) * 1024;

struct RawWrapper final {
	qint32 type = 0;
	QByteArray salt;
	QByteArray iv;
	QByteArray sealed;
	QByteArray tag;
};

struct RawMaster final {
	qint32 version = 0;
	qint32 generation = 1;
	QByteArray element;
	std::vector<RawWrapper> wrappers;
	QByteArray macData; // everything covered by the file seal
	QByteArray seal;
};

[[nodiscard]] QByteArray ReadMasterBytes(const QString &path);
[[nodiscard]] std::optional<RawMaster> ReadMasterFile(
		const QString &path,
		bool &missing);
[[nodiscard]] QString MasterFileName(const QString &basePath, bool mirror);
[[nodiscard]] QString TempFileName(const QString &target);
[[nodiscard]] std::optional<RawMaster> ReadNewestMasterFile(
		const QString &basePath,
		bool &missing);
[[nodiscard]] bool WriteMasterFile(
		const QString &target,
		const QByteArray &data);
[[nodiscard]] QString CreationMarkerName(const QString &basePath);
[[nodiscard]] bool WriteCreationMarker(
		const QString &basePath,
		const QByteArray &element,
		const QByteArray &secret);
[[nodiscard]] bool CreationWasInterrupted(
		const QString &basePath,
		const QByteArray &element,
		const QByteArray &secret);
[[nodiscard]] bool RemoveCreationMarker(const QString &basePath);

} // namespace Storage::details::SecretChatMasterFile
