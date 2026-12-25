/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/unique_qptr.h"
#include "ui/effects/round_checkbox.h"

#include <map>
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
class Row;

class Selection final {
public:
	Selection(
		not_null<InnerWidget*> inner,
		not_null<Window::SessionController*> controller,
		not_null<::Ui::RpWidget*> parent,
		not_null<::Ui::RpWidget*> header,
		Fn<bool(History*)> repaint,
		Fn<void()> modeChanged);
	~Selection();

	[[nodiscard]] int count() const { return int(_selected.size()); }
	[[nodiscard]] bool canDragToField() const;
	void prepareDrag(not_null<IndexedList*> list, not_null<QMimeData*> data);
	[[nodiscard]] bool active() const { return !_selected.empty(); }
	[[nodiscard]] bool visible() const {
		return active() || !_changing.empty();
	}
	[[nodiscard]] bool contains(History *history) const;
	[[nodiscard]] static bool CanSelect(History *history);
	[[nodiscard]] static QRect CheckRect();
	void toggle(
		not_null<IndexedList*> list,
		History *history,
		Qt::KeyboardModifiers modifiers = {});
	void updateDrag(
		not_null<IndexedList*> list,
		not_null<Row*> from,
		int y);
	[[nodiscard]] bool dragging() const { return _drag.has_value(); }
	void finishDrag();
	void remove(History *history);
	void clear(anim::type animated = anim::type::normal);
	void showMenu(std::optional<QPoint> mousePosition = {});
	void paint(QPainter &p, History *history, int width) const;

private:
	struct Drag {
		int from = 0;
		int till = 0;
		bool check = false;
		std::set<History*> changed;
	};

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
	void animate(History *history, bool checked);

	const not_null<InnerWidget*> _inner;
	const not_null<Window::SessionController*> _controller;
	const not_null<::Ui::RpWidget*> _parent;
	const not_null<::Ui::RpWidget*> _header;
	const Fn<bool(History*)> _repaint;
	const Fn<void()> _modeChanged;
	rpl::event_stream<int> _barUpdates;
	base::unique_qptr<::Ui::Declarative::Slide> _bar;
	::Ui::RpWidget *_cancelButton = nullptr;
	::Ui::RpWidget *_menuButton = nullptr;
	::Ui::ActionBar *_actions = nullptr;
	base::unique_qptr<::Ui::PopupMenu> _menu;
	std::set<History*> _selected;
	std::optional<Drag> _drag;
	History *_anchor = nullptr;
	std::map<History*, ::Ui::RoundCheckbox> _changing;
	::Ui::RoundCheckbox _check;
	rpl::lifetime _watch;
	rpl::lifetime _folderDrag;

};

} // namespace Dialogs
