/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

namespace ChatHelpers {
class Show;
} // namespace ChatHelpers

namespace Data {
enum class StickersType : uchar;
} // namespace Data

void ShowStickerPackCreator(
	std::shared_ptr<ChatHelpers::Show> show,
	Data::StickersType type);
