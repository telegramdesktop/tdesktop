/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/timer.h"
#include "base/weak_ptr.h"

class MainWidget;

namespace Dialogs {
class Widget;
} // namespace Dialogs

namespace Main {
class Session;
} // namespace Main

namespace Ui::Toast {
class Instance;
} // namespace Ui::Toast

namespace Window {

struct UndoAction {
	QString text;
	Fn<void()> commit;
	Fn<void()> undo;
	bool inChat = false;
};

class UndoToast final : public base::has_weak_ptr {
public:
	UndoToast(not_null<MainWidget*> parent, Dialogs::Widget *dialogs);
	~UndoToast();

	void show(UndoAction action);
	void raise();

private:
	void finish(bool commit);

	const not_null<MainWidget*> _parent;
	Dialogs::Widget * const _dialogs;
	UndoAction _action;
	base::weak_ptr<Ui::Toast::Instance> _toast;
	base::Timer _timer;
	int _generation = 0;
	rpl::lifetime _lifetime;

};

void ShowUndoToast(
	not_null<Main::Session*> session,
	UndoAction action,
	QWidget *source = nullptr);

} // namespace Window
