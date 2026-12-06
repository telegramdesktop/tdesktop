/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "ui/chat/message_bubble.h"

namespace Api {
struct AlbumOrder;
} // namespace Api

namespace ChatHelpers {
class Show;
} // namespace ChatHelpers

namespace Ui {
class GenericBox;
} // namespace Ui

void AlbumOrderBox(
	not_null<Ui::GenericBox*> box,
	std::shared_ptr<Api::AlbumOrder> album,
	std::shared_ptr<ChatHelpers::Show> show,
	bool alignRight,
	std::optional<Ui::BubbleRounding> rounding);
