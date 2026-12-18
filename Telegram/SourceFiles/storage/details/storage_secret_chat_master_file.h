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

[[nodiscard]] QByteArray ReadMasterBytes(
	const QString &path,
	bool *readError = nullptr);
[[nodiscard]] QString MasterFileName(const QString &basePath, bool mirror);
[[nodiscard]] QString TempFileName(const QString &target);
[[nodiscard]] bool WriteMasterFile(
		const QString &target,
		const QByteArray &data);
[[nodiscard]] QString CreationMarkerName(const QString &basePath);
[[nodiscard]] bool WriteCreationMarker(
		const QString &basePath,
		const QByteArray &element,
		const QByteArray &secret);
[[nodiscard]] QByteArray ReadCreationMarkerElement(const QString &basePath);
[[nodiscard]] bool CreationWasInterrupted(
		const QString &basePath,
		const QByteArray &element,
		const QByteArray &secret);
[[nodiscard]] bool RemoveCreationMarker(const QString &basePath);

} // namespace Storage::details::SecretChatMasterFile

