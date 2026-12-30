/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "chat_helpers/gifs_list_widget.h"

namespace ChatHelpers {

struct GifVideoScene;

class GifsListWidget::Video final {
public:
	explicit Video(not_null<GifsListWidget*> owner);

	[[nodiscard]] QWidget *widget() const;
	[[nodiscard]] bool paused() const {
		return _paused;
	}

private:
	[[nodiscard]] GifVideoScene scene();

	const not_null<GifsListWidget*> _owner;
	bool _paused = false;
	std::unique_ptr<Ui::RpWidgetWrap> _surface;

};

} // namespace ChatHelpers
