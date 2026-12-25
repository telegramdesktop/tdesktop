/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

namespace Core {

[[nodiscard]] QByteArray HandleFoldersControl(
	const QString &command,
	not_null<QObject*> context,
	Fn<void(QByteArray)> reply);

} // namespace Core
