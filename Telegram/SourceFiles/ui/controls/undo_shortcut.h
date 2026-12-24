/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

class QKeyEvent;
class QTextEdit;

namespace Ui {

class AbstractButton;
class RpWidget;

void ReserveUndoShortcut(not_null<RpWidget*> editor);
void RegisterUndoField(
	not_null<QTextEdit*> field,
	QWidget *proxy = nullptr);

void SetupUndoShortcut(
	not_null<AbstractButton*> button,
	Fn<bool()> available,
	Fn<void()> click);
[[nodiscard]] bool CanUndoToast();
bool TryUndoToast();
bool HandleUndoKey(QObject *receiver, not_null<QKeyEvent*> event);

} // namespace Ui
