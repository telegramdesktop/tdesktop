/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/object_ptr.h"

namespace Ui {
class RpWidget;
} // namespace Ui

namespace Window {
class SessionController;
} // namespace Window

namespace Settings {

[[nodiscard]] int TrendingStickerPackRowHeight(int width, bool emoji = false);
void PaintTrendingStickerPackPlaceholder(
	QPainter &p,
	int width,
	int index,
	bool emoji);

struct TrendingStickerPackRowArgs {
	uint64 id = 0;
	QString title;
	QString query;
	int count = 0;
	bool emoji = false;
	bool installed = false;
	Fn<void()> open;
	Fn<void()> install;
	Fn<void(not_null<Ui::RpWidget*>, std::optional<QPoint>)> menu;
};

[[nodiscard]] object_ptr<Ui::RpWidget> CreateTrendingStickerPackRow(
	not_null<QWidget*> parent,
	not_null<Window::SessionController*> controller,
	TrendingStickerPackRowArgs args);

} // namespace Settings
