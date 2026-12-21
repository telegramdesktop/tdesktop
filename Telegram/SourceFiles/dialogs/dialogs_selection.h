/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/unique_qptr.h"
#include "ui/effects/round_checkbox.h"

#include <set>

class History;

namespace Ui {
namespace Declarative {
class Slide;
} // namespace Declarative

class ActionBar;
struct ActionBarItem;
class PopupMenu;
class RpWidget;
} // namespace Ui

namespace Window {
class SessionController;
} // namespace Window

namespace Dialogs {

class IndexedList;
class InnerWidget;

class Selection final {
public:
	Selection(
		not_null<InnerWidget*> inner,
		not_null<Window::SessionController*> controller,
		not_null<::Ui::RpWidget*> parent,
		not_null<::Ui::RpWidget*> header,
		Fn<void(History*)> repaint,
		Fn<void()> modeChanged);
	~Selection();

	[[nodiscard]] bool active() const { return !_selected.empty(); }
	[[nodiscard]] bool visible() const {
		return active() || _animation.animating();
	}
	[[nodiscard]] bool contains(History *history) const;
	[[nodiscard]] static bool CanSelect(History *history);
	void toggle(
		not_null<IndexedList*> list,
		History *history,
		Qt::KeyboardModifiers modifiers = {});
	void remove(History *history);
	void clear(anim::type animated = anim::type::normal);
	void showMenu(std::optional<QPoint> mousePosition = {});
	void paint(QPainter &p, History *history, int width) const;

private:
	enum Action { Read, Mute, Archive, Pin, ActionCount };
	enum class Operation { Clear, Block, Delete };
	[[nodiscard]] std::vector<::Ui::ActionBarItem> actions();
	void setupBar();
	[[nodiscard]] QPoint menuPosition() const;
	void refresh(anim::type animated = anim::type::normal);
	void watchActions();
	void pin(bool pinned);
	[[nodiscard]] bool allowed(Operation operation) const;
	void confirm(Operation operation);
	void animate(std::set<History*> changed, bool checked);

	const not_null<InnerWidget*> _inner;
	const not_null<Window::SessionController*> _controller;
	const not_null<::Ui::RpWidget*> _parent;
	const not_null<::Ui::RpWidget*> _header;
	const Fn<void(History*)> _repaint;
	const Fn<void()> _modeChanged;
	rpl::event_stream<int> _barUpdates;
	base::unique_qptr<::Ui::Declarative::Slide> _bar;
	::Ui::RpWidget *_cancelButton = nullptr;
	::Ui::RpWidget *_menuButton = nullptr;
	::Ui::ActionBar *_actions = nullptr;
	base::unique_qptr<::Ui::PopupMenu> _menu;
	std::set<History*> _selected;
	History *_anchor = nullptr;
	std::set<History*> _changing;
	::Ui::RoundCheckbox _check;
	::Ui::Animations::Simple _animation;
	rpl::lifetime _watch;

};

} // namespace Dialogs
