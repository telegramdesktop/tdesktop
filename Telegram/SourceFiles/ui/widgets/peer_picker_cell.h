/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/basic_types.h"

class QPainter;
class QRect;

namespace style {
struct PeerPickerCell;
} // namespace style

namespace Ui {

void PaintPickerTile(
	QPainter &p,
	const style::PeerPickerCell &st,
	QRect cell,
	const QString &title,
	bool active,
	Fn<void(QRect)> paintIcon);

} // namespace Ui
