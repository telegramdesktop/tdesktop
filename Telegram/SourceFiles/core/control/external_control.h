/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

namespace Core {

inline constexpr auto kProxyCheckDeadline = 30000;

[[nodiscard]] bool HasThemeExtension(const QString &path);

[[nodiscard]] QByteArray HandleExternalControl(
	const QString &command,
	not_null<QObject*> context,
	Fn<void(QByteArray)> reply);

} // namespace Core
