/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

namespace Data {
enum class StickersType : uchar;
} // namespace Data

namespace Window {
class SessionController;
} // namespace Window

namespace Settings {

void SelectStickerPacks(
	not_null<Window::SessionController*> controller,
	Data::StickersType type,
	uint64 first);

} // namespace Settings
