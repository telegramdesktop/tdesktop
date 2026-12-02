/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "ui/effects/round_checkbox.h"

namespace style {
struct PeerPickerCell;
} // namespace style

namespace Ui {

struct PeerPickerContent {
	QString title;
	QString subtitle;
	Fn<void(QPainter &, QRect)> paintAvatar;
	Fn<void(QPainter &, QRect)> paintTitleIcon;
	bool selected = false;
	bool rounded = false;
	bool opensPage = false;
};

class PeerPickerCell {
public:
	PeerPickerCell(const style::PeerPickerCell &st, Fn<void()> update);

	void paint(
		QPainter &p,
		QRect cell,
		bool list,
		const PeerPickerContent &content);

private:
	const style::PeerPickerCell &_st;
	RoundCheckbox _check;
	Animations::Simple _scale;
	Fn<void()> _update;
	bool _initialized = false;

};

void PaintAvatarStackLabel(
	QPainter &p,
	const style::PeerPickerCell &st,
	QRect cell,
	int top,
	const QString &title,
	int count,
	Fn<void(int index, QRect rect)> paintAvatar);

void PaintPickerTile(
	QPainter &p,
	const style::PeerPickerCell &st,
	QRect cell,
	const QString &title,
	bool active,
	Fn<void(QRect)> paintIcon);

} // namespace Ui
