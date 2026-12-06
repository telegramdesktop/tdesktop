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

namespace Ui {
class ChatTheme;
class RpWidget;
} // namespace Ui

struct AlbumOrderPreview {
	not_null<Ui::RpWidget*> widget;
	int contentInset = 0;
	Fn<void()> save;
};

[[nodiscard]] AlbumOrderPreview MakeAlbumFileOrderPreview(
	not_null<Ui::RpWidget*> parent,
	std::shared_ptr<Api::AlbumOrder> album,
	rpl::producer<std::shared_ptr<Ui::ChatTheme>> themes,
	std::optional<Ui::BubbleRounding> rounding,
	Fn<void()> close);
