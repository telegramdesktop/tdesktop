/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

namespace Ui {

class RpWidget;

[[nodiscard]] int UndoButtonWidth(
	const QString &text,
	bool countdown = true);

void AddUndoButton(
	not_null<RpWidget*> parent,
	const QString &text,
	rpl::producer<crl::time> finish,
	crl::time total,
	Fn<bool()> active,
	Fn<void()> click,
	Fn<void()> timeout,
	rpl::producer<int> bottomRowHeight = rpl::single(0));

} // namespace Ui
