/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "chat_helpers/emoji_picker_navigation.h"

#include "chat_helpers/emoji_picker_overlay.h"
#include "chat_helpers/tabbed_selector_shortcuts.h"
#include "ui/controls/tabbed_search.h"

#include <QtGui/QKeyEvent>
#include <QtWidgets/QApplication>
#include <QtWidgets/QTextEdit>

namespace ChatHelpers {

PanelKeyTargets EmojiPickerOverlay::keyTargets() {
	return { this, _search ? _search->rawTextEdit().get() : nullptr };
}

bool EmojiPickerOverlay::eventFilter(QObject *object, QEvent *event) {
	const auto type = event->type();
	if (type == QEvent::MouseButtonPress && IsPanelDescendant(this, object)) {
		clearCursor();
	} else if (type == QEvent::KeyPress || type == QEvent::ShortcutOverride) {
		const auto handle = [=](QKeyEvent *key, bool search) {
			return handleKey(key, search);
		};
		return keyTargets().filter(object, event, 0, handle);
	}
	return false;
}

bool EmojiPickerOverlay::handleKey(QKeyEvent *event, bool search) {
	const auto key = event->key();
	if (!search
		&& expanded()
		&& _search->isHidden()
		&& _stripIndex < 0
		&& IsGridMoveKey(key, true)) {
		_expandAnim.stop();
		applyExpandProgress();
		search = true;
	}
	const auto focus = search ? PickerFocus::Search
		: (_gridIndex >= 0) ? PickerFocus::Grid : PickerFocus::Strip;
	const auto typing = !event->text().isEmpty()
		&& event->text().front().isPrint();
	const auto action = PickerKeyAction(
		focus,
		key,
		event->modifiers(),
		typing,
		expanded(),
		inFirstRow());
	switch (action) {
	case PickerAction::Ignore:
		return false;
	case PickerAction::Submit:
		if (!event->isAutoRepeat()) {
			_submitRequests.fire({});
		}
		break;
	case PickerAction::Collapse:
		if (!_query.empty()) {
			_search->cancel();
			_search->stealFocus();
		} else {
			setExpanded(false);
		}
		break;
	case PickerAction::Strip:
		moveStrip(key);
		break;
	case PickerAction::Grid:
		moveGrid(IsGridMoveKey(key, false) ? key : Qt::Key_Down);
		break;
	case PickerAction::Type:
	case PickerAction::Search:
		if (!_search) {
			return false;
		}
		clearCursor();
		setExpanded(true);
		if (action == PickerAction::Type && _search->isHidden()) {
			_expandAnim.stop();
			applyExpandProgress();
		}
		if (!_search->isHidden()) {
			_search->stealFocus();
		}
		if (action == PickerAction::Type) {
			return keyTargets().forwardToSearch(event);
		}
		break;
	case PickerAction::Toggle:
		if (!event->isAutoRepeat()) {
			toggleCursor();
		}
		break;
	}
	return true;
}

} // namespace ChatHelpers
