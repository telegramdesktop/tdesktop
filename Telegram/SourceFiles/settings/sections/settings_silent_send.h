/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

namespace Ui {
class RpWidget;
} // namespace Ui

namespace Settings {

void SetupSilentSendToggle(
	not_null<Ui::RpWidget*> section,
	not_null<Ui::RpWidget*> first,
	not_null<Ui::RpWidget*> second,
	bool silent,
	Fn<void(bool)> changed);

} // namespace Settings
