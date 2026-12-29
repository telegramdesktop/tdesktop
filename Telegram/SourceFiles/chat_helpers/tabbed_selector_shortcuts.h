/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "chat_helpers/tabbed_grid_navigation.h"

#include <QtGui/QKeyEvent>
#include <QtGui/QWindow>
#include <QtWidgets/QApplication>
#include <QtWidgets/QWidget>

namespace ChatHelpers {

[[nodiscard]] inline bool IsPanelFindKey(QKeyEvent *event) {
	return event->key() == Qt::Key_F
		&& event->modifiers() == Qt::ControlModifier;
}

[[nodiscard]] inline bool IsPanelDescendant(
		const QObject *panel,
		const QObject *object) {
	for (auto parent = object->parent(); parent; parent = parent->parent()) {
		if (parent == panel) {
			return true;
		}
	}
	return false;
}

struct PanelKeyTargets {
	QWidget *panel = nullptr;
	QWidget *search = nullptr;

	[[nodiscard]] QWidget *focused() const {
		const auto focus = QApplication::focusWidget();
		return (focus == panel || focus == search) ? focus : nullptr;
	}

	bool forwardToSearch(QKeyEvent *event) const {
		if (!search || !search->hasFocus()) {
			return false;
		}
		QCoreApplication::sendEvent(search, event);
		return true;
	}

	template <typename Handler>
	bool filter(
			QObject *receiver,
			QEvent *event,
			int count,
			Handler handle) const {
		const auto focus = focused();
		const auto type = event->type();
		if ((type != QEvent::KeyPress && type != QEvent::ShortcutOverride)
			|| !focus
			|| !panel->isVisible()
			|| QApplication::activePopupWidget()) {
			return false;
		}
		const auto key = static_cast<QKeyEvent*>(event);
		if (type == QEvent::KeyPress) {
			return receiver == focus && handle(key, focus == search);
		} else if (receiver != focus
			&& receiver != panel->window()->windowHandle()) {
			return false;
		}
		const auto index = PanelTabIndex(
			key->key(),
			key->modifiers(),
			count,
			0);
		if (index < 0 && !(search && IsPanelFindKey(key))) {
			return false;
		}
		key->accept();
		return true;
	}
};

} // namespace ChatHelpers
