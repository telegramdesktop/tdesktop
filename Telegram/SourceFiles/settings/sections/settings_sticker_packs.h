/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

namespace Data {
class StickersSet;
enum class StickersType : uchar;
} // namespace Data

namespace Ui {
class VerticalLayout;
} // namespace Ui

namespace Window {
class SessionController;
} // namespace Window

namespace Settings {

class StickerPackSelection;

enum class StickerPacksList {
	Installed,
	Featured,
	FeaturedEmoji,
	Archived,
	Created,
};

rpl::producer<bool> AddStickerPacks(
	not_null<Ui::VerticalLayout*> container,
	not_null<Window::SessionController*> controller,
	Data::StickersType type,
	StickerPacksList list,
	StickerPackSelection *selection = nullptr,
	Fn<void(not_null<Data::StickersSet*>)> choose = nullptr);

} // namespace Settings
