/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/reactions/history_view_reactions_selector_keyboard.h"

#include "chat_helpers/emoji_list_widget.h"
#include "history/history_item.h"
#include "ui/widgets/popup_menu.h"
#include "ui/widgets/scroll_area.h"
#include "window/window_session_controller.h"

#include "styles/style_chat.h"
#include "styles/style_chat_helpers.h"

#include <QtGui/QKeyEvent>
#include <QtGui/QPainter>
#include <QtWidgets/QApplication>

namespace HistoryView::Reactions {

void Selector::enableMenuKeyboardNavigation() {
	_keyboard.enabled = true;
	QCoreApplication::instance()->installEventFilter(this);
}

bool Selector::eventFilter(QObject *obj, QEvent *e) {
	const auto type = e->type();
	if (_expandScheduled
		&& type == QEvent::MouseButtonPress
		&& !QRect(mapToGlobal(QPoint()), size()).contains(
			static_cast<QMouseEvent*>(e)->globalPosition().toPoint())) {
		_escapes.fire({});
		return false;
	}
	if (!_keyboard.enabled
		|| (type != QEvent::KeyPress
			&& type != QEvent::MouseMove
			&& type != QEvent::MouseButtonPress)
		|| !isVisible()) {
		return RpWidget::eventFilter(obj, e);
	}
	const auto target = qobject_cast<QWidget*>(obj);
	if (!target || target->window() != window()) {
		return RpWidget::eventFilter(obj, e);
	}
	if (type == QEvent::MouseButtonPress
		|| (type == QEvent::MouseMove
			&& static_cast<QMouseEvent*>(e)->globalPosition().toPoint()
				!= _keyboard.pointerPosition)) {
		if (_keyboard.index >= 0 && !_expandScheduled) {
			_keyboard.index = -1;
			setSelected(-1);
			update();
			if (target == this && type == QEvent::MouseButtonPress) {
				const auto mouse = static_cast<QMouseEvent*>(e);
				setSelected(lookupSelectedIndex(mouse->position().toPoint()));
			}
		}
		if (_list) {
			_list->clearKeyboardSelection();
		}
	} else if (type == QEvent::KeyPress) {
		_keyboard.pointerPosition = QCursor::pos();
		if (handleMenuKey(target, static_cast<QKeyEvent*>(e))) {
			return true;
		}
	}
	return RpWidget::eventFilter(obj, e);
}

bool Selector::handleMenuKey(QWidget *target, QKeyEvent *e) {
	const auto key = e->key();
	const auto vertical = key == Qt::Key_Up || key == Qt::Key_Down;
	const auto horizontal = key == Qt::Key_Left || key == Qt::Key_Right;
	const auto edge = key == Qt::Key_Home || key == Qt::Key_End;
	const auto activate = key == Qt::Key_Return
		|| key == Qt::Key_Enter
		|| key == Qt::Key_Space;
	const auto tab = key == Qt::Key_Tab || key == Qt::Key_Backtab;
	const auto page = key == Qt::Key_PageUp || key == Qt::Key_PageDown;
	const auto move = vertical || horizontal || edge || page;
	const auto menu = static_cast<Ui::PopupMenu*>(parentWidget());
	const auto actions = menu->menu();
	const auto popup = QApplication::activePopupWidget();
	if (popup && popup != menu) {
		return false;
	}
	if (e->modifiers() & (Qt::ControlModifier
		| Qt::AltModifier
		| Qt::MetaModifier)) {
		return false;
	}
	if (_expandScheduled) {
		if (!_expandFinished) {
			return _keyboard.expanding
				&& (move || activate || tab);
		}
		const auto inPickerChild = isAncestorOf(target);
		if (inPickerChild && key != Qt::Key_Down && !tab) {
			return false;
		}
		if (tab || move) {
			actions->clearSelection();
			if (tab && !inPickerChild && _list->focusSearch()) {
				return true;
			}
			setFocus(Qt::OtherFocusReason);
			moveGridSelection(tab ? Qt::Key_Down : key);
			return true;
		} else if (activate) {
			if (!e->isAutoRepeat()) {
				_list->activateKeyboardSelection();
			}
			return true;
		}
		return false;
	}
	if (_keyboard.index < 0) {
		if (!vertical || !_strip || !_strip->count()) {
			return false;
		}
		const auto &items = actions->items();
		const auto selected = actions->findSelectedAction();
		const auto enabled = [](const auto &item) {
			return item->isEnabled() && !item->isSeparator();
		};
		const auto first = std::find_if(items.begin(), items.end(), enabled);
		const auto last = std::find_if(items.rbegin(), items.rend(), enabled);
		const auto atFirst = first != items.end() && first->get() == selected;
		const auto enter = (key == Qt::Key_Up)
			? (!selected || atFirst)
			: (last != items.rend() && last->get() == selected);
		if (!enter) {
			return false;
		}
		actions->clearSelection();
		_keyboard.index = 0;
	} else if (vertical) {
		_keyboard.index = -1;
		setSelected(-1);
		update();
		return false;
	} else if (horizontal) {
		const auto delta = (key == Qt::Key_Right) ? 1 : -1;
		_keyboard.index = std::clamp(
			_keyboard.index + delta,
			0,
			_strip->count() - 1);
	} else if (edge) {
		_keyboard.index = (key == Qt::Key_Home) ? 0 : _strip->count() - 1;
	} else if (activate) {
		if (!e->isAutoRepeat()) {
			const auto selected = _strip->selected();
			_keyboard.expanding = (selected == Strip::AddedButton::Expand);
			activateStripSelection();
		}
		return true;
	} else {
		return false;
	}
	_strip->setSelected(_keyboard.index);
	update();
	return true;
}

void Selector::moveGridSelection(int key) {
	const auto cell = _list->moveKeyboardSelection(key);
	if (!cell.isEmpty()) {
		const auto y = _list->y() + cell.y();
		_scroll->scrollToY(y, y + cell.height());
	}
}

void Selector::paintKeyboardSelection(QPainter &p) {
	if (_keyboard.index < 0) {
		return;
	}
	const auto x = _skipx + _keyboard.index * _size;
	const auto rect = QRect(
		_inner.x() + x,
		_inner.y() + _skipy - skipYBubbleUpShift(),
		_size,
		_size);
	p.save();
	p.setRenderHint(QPainter::Antialiasing);
	p.setPen(Qt::NoPen);
	p.setBrush(st::emojiPanHover);
	p.drawRoundedRect(rect, st::emojiPanRadius, st::emojiPanRadius);
	p.restore();
}

AttachSelectorResult AttachSelectorToMenu(
		not_null<Ui::PopupMenu*> menu,
		not_null<Window::SessionController*> controller,
		QPoint desiredPosition,
		not_null<HistoryItem*> item,
		Fn<void(ChosenReaction)> chosen,
		TextWithEntities about,
		std::optional<int> *collapsedTop) {
	const auto result = AttachSelectorToMenu(
		menu,
		desiredPosition,
		st::reactPanelEmojiPan,
		controller->uiShow(),
		Data::LookupPossibleReactions(item, true),
		std::move(about));
	if (!result) {
		return result.error();
	}
	const auto selector = *result;
	selector->enableMenuKeyboardNavigation();
	const auto itemId = item->fullId();

	selector->chosen() | rpl::on_next([=](ChosenReaction reaction) {
		menu->hideMenu();
		reaction.context = itemId;
		chosen(std::move(reaction));
	}, selector->lifetime());

	selector->escapes() | rpl::on_next([=] {
		menu->hideMenu();
	}, selector->lifetime());

	const auto weak = base::make_weak(controller);
	controller->enableGifPauseReason(Window::GifPauseReason::MediaPreview);
	QObject::connect(
		menu.get(),
		&QObject::destroyed,
		[weak] {
			if (const auto strong = weak.get()) {
				strong->disableGifPauseReason(
					Window::GifPauseReason::MediaPreview);
			}
		});

	if (collapsedTop) {
		*collapsedTop = selector->collapsedTopInParent();
	}
	return AttachSelectorResult::Attached;
}

} // namespace HistoryView::Reactions
