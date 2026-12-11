/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/unique_qptr.h"
#include "settings/settings_type.h"

namespace Ui {
class RpWidget;
} // namespace Ui

namespace Window {
class SessionNavigation;
} // namespace Window

namespace Settings {

[[nodiscard]] Type GiftMarketId();

[[nodiscard]] base::unique_qptr<Ui::RpWidget> CreateGiftMarketBalance(
	not_null<QWidget*> parent,
	not_null<Window::SessionNavigation*> navigation,
	int height);

} // namespace Settings
