/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "window/window_undo_toast.h"

#include "core/application.h"
#include "dialogs/dialogs_widget.h"
#include "lang/lang_keys.h"
#include "main/main_account.h"
#include "main/main_session.h"
#include "mainwidget.h"
#include "mainwindow.h"
#include "ui/controls/undo_button.h"
#include "ui/toast/toast.h"
#include "window/window_adaptive.h"
#include "window/window_session_controller.h"

#include "styles/style_chat.h"
#include "styles/style_chat_helpers.h"
#include "styles/style_window.h"

namespace Window {
namespace {

constexpr auto kUndoDuration = crl::time(5000);

} // namespace

UndoToast::UndoToast(
	not_null<MainWidget*> parent,
	Dialogs::Widget *dialogs)
: _parent(parent)
, _dialogs(dialogs)
, _timer([=] { finish(true); }) {
}

UndoToast::~UndoToast() {
	if (const auto toast = _toast.get()) {
		toast->hide();
	}
	if (_timer.isActive() && _action.commit) {
		auto &session = _parent->session();
		if (!Core::Quitting() && !session.account().destroyingSession()) {
			crl::on_main(&session, std::move(_action.commit));
		}
	}
}

void UndoToast::show(UndoAction action, QWidget *overlay) {
	const auto weak = base::make_weak(this);
	const auto session = base::make_weak(&_parent->session());
	const auto source = QPointer<QWidget>(overlay);
	finish(true);
	if (!weak) {
		if (session && action.commit) {
			crl::on_main(session, std::move(action.commit));
		}
		return;
	}
	_action = std::move(action);
	if (!_action.duration) {
		_action.duration = kUndoDuration;
	}
	_deadline = crl::now() + _action.duration;
	_timer.callOnce(_action.duration, Qt::PreciseTimer);

	const auto controller = _parent->controller();
	const auto initial = controller->activeChatCurrent();
	const auto chat = (!source
		&& _action.chat
		&& initial.peer() == _action.chat)
		? _parent->chatColumn()
		: nullptr;
	if (source) {
		present(source.data(), nullptr);
	} else if (chat) {
		present(chat, chat);
	} else if (!_dialogs) {
		present(_parent, nullptr);
	} else {
		rpl::combine(
			_dialogs->widthValue(),
			_dialogs->shownValue()
		) | rpl::map([](int width, bool shown) {
			return shown && width >= st::columnMinimalWidthLeft;
		}) | rpl::distinct_until_changed(
		) | rpl::on_next([=](bool list) {
			const auto column = _parent->chatColumn();
			if (list) {
				present(_dialogs, nullptr);
			} else if (column && column->isVisible()) {
				present(column, column);
			} else {
				present(_parent, nullptr);
			}
		}, _lifetime);
	}
	controller->activeChatChanges() | rpl::on_next([=](Dialogs::Key key) {
		if (key != initial
			&& (chat
				|| !_dialogs
				|| _dialogs->width() < st::columnMinimalWidthLeft
				|| controller->adaptive().isOneColumn())) {
			finish(true);
		}
	}, _lifetime);
}

void UndoToast::present(
		not_null<QWidget*> parent,
		AbstractSectionWidget *chat) {
	hide(false);
	const auto generation = ++_generation;
	const auto &st = st::historyPremiumToast;
	const auto undo = tr::lng_undo_action(tr::now);
	const auto countdown = bool(_action.commit);
	const auto skip = Ui::UndoButtonWidth(undo, countdown)
		- st.padding.right();
	auto config = Ui::Toast::Config{
		.text = _action.text,
		.iconLottie = _action.iconLottie,
		.iconLottieSize = st::toastLottieIconSize,
		.padding = rpl::single(QMargins(0, 0, skip, 0)),
		.st = &st,
		.attach = RectPart::Bottom,
		.acceptinput = true,
		.infinite = true,
	};
	if (chat) {
		config.addToAttachSide = rpl::merge(
			chat->sizeValue() | rpl::to_empty,
			_parent->floatPlayerAreaUpdates()
		) | rpl::map([=] {
			const auto rect = chat->mapFromGlobal(
				chat->floatPlayerAvailableRect());
			return std::max(chat->height() - rect.y() - rect.height(), 0);
		}) | rpl::distinct_until_changed();
	}
	_toast = Ui::Toast::Show(parent, std::move(config));
	const auto widget = _toast->widget();
	Ui::AddUndoButton(
		widget,
		undo,
		rpl::single(_deadline),
		countdown ? _action.duration : 0,
		crl::guard(this, [=] {
			if (_generation == generation) {
				finish(crl::now() >= _deadline);
			}
		}),
		[] {});
	if (parent == _dialogs) {
		widget->heightValue() | rpl::on_next([=](int height) {
			_dialogs->setUndoToastHeight(height + st.margin.bottom());
		}, _placement);
	}
}

void UndoToast::raise() {
	if (const auto toast = _toast.get()) {
		toast->widget()->raise();
	}
}

void UndoToast::hide(bool animated) {
	_placement.destroy();
	if (_dialogs) {
		_dialogs->setUndoToastHeight(0);
	}
	if (const auto old = base::take(_toast).get()) {
		old->widget()->setEnabled(false);
		if (animated) {
			old->hideAnimated();
		} else {
			old->hide();
		}
	}
}

void UndoToast::finish(bool commit) {
	if (!_action.undo && !_action.commit) {
		return;
	}
	_timer.cancel();
	_lifetime.destroy();
	++_generation;
	const auto action = base::take(_action);
	hide(true);
	if (const auto &callback = commit ? action.commit : action.undo) {
		callback();
	}
}

void ShowUndoToast(
		not_null<Main::Session*> session,
		UndoAction action,
		QWidget *source) {
	auto target = (MainWidget*)nullptr;
	for (const auto &controller : session->windows()) {
		const auto window = controller->widget();
		const auto content = window->sessionContent();
		if (!content || content->controller() != controller) {
			continue;
		}
		const auto matches = source
			? (source->window() == window)
			: window->isActiveWindow();
		if (matches) {
			target = content;
			break;
		} else if (!target || controller->isPrimary()) {
			target = content;
		}
	}
	if (target) {
		target->undoToast().show(std::move(action), source);
	} else if (action.commit) {
		action.commit();
	}
}

} // namespace Window
