/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#ifdef TDESKTOP_WIDGET_HELPER_PINNED
#include "widget_helper_identity.h"
#endif // TDESKTOP_WIDGET_HELPER_PINNED

#include <chrono>
#include <span>

namespace Platform::WidgetHelper::details {

constexpr auto kRelayEndWait = std::chrono::milliseconds(1000);

[[nodiscard]] QString SystemError(const char *call, int error);
[[nodiscard]] QByteArray BundledPath(const char *relative);

#ifdef TDESKTOP_WIDGET_HELPER_PINNED
struct RequirementText {
	QString text;
	QString check;
	QString error;
};

[[nodiscard]] RequirementText HelperRequirementText(
	const QString &identifier,
	const QByteArray &path,
	std::span<const BuiltDigest> digests);
#endif // TDESKTOP_WIDGET_HELPER_PINNED

} // namespace Platform::WidgetHelper::details
