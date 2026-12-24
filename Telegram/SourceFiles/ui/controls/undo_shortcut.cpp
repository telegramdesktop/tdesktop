/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "ui/controls/undo_shortcut.h"

#include "base/event_filter.h"
#include "ui/abstract_button.h"
#include "ui/qt_object_factory.h"
#include "ui/rect.h"

#ifdef Q_OS_MAC
#include "platform/mac/global_menu_mac.h"
#endif // Q_OS_MAC

#include <QtGui/QKeyEvent>
#include <QtWidgets/QApplication>
#include <QtWidgets/QTextEdit>

namespace Ui {
namespace {

struct Focus {
	QWidget *widget = nullptr;
	QTextEdit *field = nullptr;
	bool reserved = false;
};

struct Request {
	QTextEdit *field = nullptr;
	AbstractButton *button = nullptr;
};

struct WindowShortcuts {
	rpl::event_stream<not_null<Focus*>> focus;
	rpl::event_stream<not_null<Request*>> requests;
	bool consumed = false;
};

[[nodiscard]] QEvent::Type LookupType() {
	static const auto Result = QEvent::Type(QEvent::registerEventType());
	return Result;
}

struct Lookup final : QEvent {
	Lookup();

	WindowShortcuts *result = nullptr;
};

Lookup::Lookup() : QEvent(LookupType()) {
}

[[nodiscard]] WindowShortcuts *Find(QWidget *window) {
	if (!window) {
		return nullptr;
	}
	auto lookup = Lookup();
	QApplication::sendEvent(window, &lookup);
	return lookup.result;
}

[[nodiscard]] not_null<WindowShortcuts*> Ensure(not_null<QWidget*> window) {
	if (const auto existing = Find(window)) {
		return existing;
	}
	const auto state = CreateChild<WindowShortcuts>(window.get());
	base::install_event_filter(window, [=](not_null<QEvent*> event) {
		if (event->type() != LookupType()) {
			return base::EventFilterResult::Continue;
		}
		static_cast<Lookup*>(event.get())->result = state;
		return base::EventFilterResult::Cancel;
	});
	return state;
}

void ObserveFocus(
		not_null<QWidget*> widget,
		Fn<void(not_null<Focus*>)> callback) {
	const auto lifetime = CreateChild<rpl::lifetime>(widget.get());
	const auto subscribe = [=] {
		*lifetime = Ensure(widget->window())->focus.events(
		) | rpl::on_next(callback);
	};
	if (widget->isVisible()) {
		subscribe();
	}
	base::install_event_filter(widget, [=](not_null<QEvent*> event) {
		if (event->type() == QEvent::Show) {
			subscribe();
		} else if (event->type() == QEvent::Hide) {
			lifetime->destroy();
		}
		return base::EventFilterResult::Continue;
	});
}

[[nodiscard]] Focus QueryFocus(not_null<WindowShortcuts*> state) {
	auto result = Focus{ QApplication::focusWidget() };
	state->focus.fire(&result);
	return result;
}

void UpdateMenu() {
#ifdef Q_OS_MAC
	Platform::RequestUpdateGlobalMenu();
#endif // Q_OS_MAC
}

[[nodiscard]] AbstractButton *ActiveButton(WindowShortcuts *state) {
	if (!state
		|| !state->requests.has_consumers()
		|| QApplication::activePopupWidget()) {
		return nullptr;
	}
	const auto focus = QueryFocus(state);
	if (focus.reserved
		|| (focus.widget
			&& focus.widget->window() != QApplication::activeWindow())
		|| (focus.widget
			&& !focus.field
			&& focus.widget->testAttribute(Qt::WA_InputMethodEnabled))) {
		return nullptr;
	}
	auto request = Request{ focus.field };
	state->requests.fire(&request);
	return request.button;
}

bool Activate(AbstractButton *button) {
	if (!button) {
		return false;
	}
	button->clicked(Qt::NoModifier, Qt::LeftButton);
	return true;
}

} // namespace

void ReserveUndoShortcut(not_null<RpWidget*> editor) {
	ObserveFocus(editor, [=](not_null<Focus*> focus) {
		if (editor == focus->widget
			|| (focus->widget && editor->isAncestorOf(focus->widget))) {
			focus->reserved = true;
		}
	});
}

void RegisterUndoField(not_null<QTextEdit*> field, QWidget *proxy) {
	ObserveFocus(field, [=](not_null<Focus*> focus) {
		if (focus->widget == field) {
			focus->field = field;
		}
	});
	if (proxy) {
		const auto weak = QPointer<QTextEdit>(field.get());
		ObserveFocus(proxy, [=](not_null<Focus*> focus) {
			if (focus->widget == proxy) {
				focus->field = weak.data();
			}
		});
	}
}

void SetupUndoShortcut(
		not_null<AbstractButton*> button,
		Fn<bool()> available,
		Fn<void()> click) {
	const auto window = button->window();
	const auto owner = Ensure(window);
	auto &lifetime = button->lifetime();
	const auto initial = lifetime.make_state<QPointer<QTextEdit>>(
		QueryFocus(owner).field);
	if (const auto field = initial->data()) {
		const auto edited = [=] { initial->clear(); };
		QObject::connect(field, &QTextEdit::textChanged, button, edited);
	}
	button->setClickedCallback([=, click = std::move(click)] {
		if (available()) {
			click();
		}
	});
	owner->requests.events(
	) | rpl::on_next([=](not_null<Request*> request) {
		if (button->window() != window
			|| !button->isVisible()
			|| !button->isEnabled()
			|| !available()) {
			return;
		}
		const auto pos = button->mapTo(window, rect::center(button->rect()));
		if (window->childAt(pos) == button) {
			const auto field = request->field;
			request->button = (field
				&& field != initial->data()
				&& field->document()->isUndoAvailable())
				? nullptr
				: button.get();
		}
	}, lifetime);
	lifetime.add(UpdateMenu);
	UpdateMenu();
}

bool CanUndoToast() {
	return ActiveButton(Find(QApplication::activeWindow())) != nullptr;
}

bool TryUndoToast() {
	return Activate(ActiveButton(Find(QApplication::activeWindow())));
}

bool HandleUndoKey(QObject *receiver, not_null<QKeyEvent*> event) {
	if (!event->matches(QKeySequence::Undo)) {
		return false;
	}
	const auto focus = QApplication::focusWidget();
	const auto window = QApplication::activeWindow();
	if (receiver != (focus ? focus : window)) {
		return false;
	}
	const auto state = Find(window);
	if (!state) {
		return false;
	} else if (event->isAutoRepeat()) {
		return state->consumed;
	}
	const auto shortcut = ActiveButton(state);
	state->consumed = (shortcut != nullptr);
	return Activate(shortcut);
}

} // namespace Ui
