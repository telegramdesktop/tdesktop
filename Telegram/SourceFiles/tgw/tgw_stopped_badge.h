/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

namespace style {
struct TgwStoppedBadge;
} // namespace style

namespace Ui {
struct CornersPixmaps;
} // namespace Ui

namespace Tgw {

void PaintStoppedBadge(
	QPainter &p,
	QRect area,
	const style::TgwStoppedBadge &st,
	style::color bg,
	const Ui::CornersPixmaps &corners,
	style::color fg);

} // namespace Tgw
