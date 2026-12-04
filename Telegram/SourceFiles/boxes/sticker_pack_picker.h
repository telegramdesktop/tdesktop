/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

class DocumentData;

namespace ChatHelpers {
class Show;
} // namespace ChatHelpers

namespace Data {
enum class StickersType : uchar;
} // namespace Data

void ShowStickerPackPicker(
	std::shared_ptr<ChatHelpers::Show> show,
	Data::StickersType type,
	Fn<void(not_null<DocumentData*>)> chosen);
