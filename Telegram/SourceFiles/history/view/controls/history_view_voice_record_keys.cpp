/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/controls/history_view_voice_record_keys.h"

#include "history/view/history_view_list_widget.h"
#include "history/history_inner_widget.h"
#include "ui/widgets/fields/input_field.h"

#include <QtGui/QWindow>
#include <QtWidgets/QApplication>
#include <QtWidgets/QTextEdit>

namespace HistoryView::Controls {
namespace {

[[nodiscard]] bool FocusAtComposer(
		not_null<QWidget*> composer,
		not_null<QWidget*> container) {
	const auto window = composer->window();
	const auto focused = window->focusWidget();
	if (!focused
		|| focused == window
		|| focused == composer.get()
		|| focused == container.get()) {
		return true;
	} else if (dynamic_cast<HistoryInner*>(focused)
		|| dynamic_cast<ListWidget*>(focused)) {
		return container->isAncestorOf(focused);
	}
	const auto parent = focused->parentWidget();
	const auto field = dynamic_cast<Ui::InputField*>(
		(parent == composer.get()) ? focused : parent);
	return field
		&& (field->parentWidget() == composer.get())
		&& (focused == field || focused == field->rawTextEdit().get());
}

} // namespace

not_null<QObject*> KeyPressSource(not_null<QWidget*> widget) {
	const auto window = widget->window();
	if (const auto handle = window->windowHandle()) {
		return handle;
	}
	return window;
}

bool KeyMeantForComposer(
		not_null<QWidget*> composer,
		not_null<QWidget*> container) {
	return !QApplication::activePopupWidget()
		&& !QWidget::keyboardGrabber()
		&& FocusAtComposer(composer, container);
}

void FocusComposer(
		not_null<QWidget*> composer,
		not_null<QWidget*> container) {
	if (!FocusAtComposer(composer, container)) {
		composer->setFocus();
	}
}

} // namespace HistoryView::Controls
