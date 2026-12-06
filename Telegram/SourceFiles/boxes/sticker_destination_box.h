/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "data/data_types.h"

namespace ChatHelpers {
class Show;
} // namespace ChatHelpers

namespace Api {

void ChooseStickerDestination(
	std::shared_ptr<ChatHelpers::Show> show,
	Fn<void(StickerSetIdentifier, QString)> chosen);

} // namespace Api
