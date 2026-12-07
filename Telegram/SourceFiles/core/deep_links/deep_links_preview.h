/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "settings/settings_type.h"

namespace Core::DeepLinks {

struct PreviewHandlers {
	Fn<bool(::Settings::Type, const QString&)> showSettingsControl;
	Fn<void()> showVersion;
};

} // namespace Core::DeepLinks
