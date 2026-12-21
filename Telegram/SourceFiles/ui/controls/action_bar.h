/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "ui/controls/declarative_animated_layout.h"
#include "ui/widgets/menu/menu_common.h"
#include "ui/rp_widget.h"

#include <map>

namespace style {
struct IconButton;
} // namespace style

namespace Ui {

class PopupMenu;

struct ActionBarItem {
	int key = 0;
	QString text;
	const style::icon *icon = nullptr;
	Fn<void()> execute;
};

class ActionBar final : public RpWidget {
public:
	ActionBar(
		QWidget *parent,
		const style::IconButton &st,
		int maxActions,
		int maxStep,
		Declarative::Transition transition);

	void setActions(std::vector<ActionBarItem> actions);
	void fillMenu(
		not_null<PopupMenu*> menu,
		Menu::TriggeredSource source) const;

protected:
	void showEvent(QShowEvent *e) override;
	void resizeEvent(QResizeEvent *e) override;

private:
	class Button;

	[[nodiscard]] int shownCount() const;
	void layoutButtons(anim::type animated);

	const style::IconButton &_st;
	const int _maxActions;
	const int _maxStep;
	std::vector<ActionBarItem> _actions;
	const Declarative::Transition _transition;
	std::map<int, Button*> _buttons;
	Declarative::AnimatedLayout _layout;

};

namespace Declarative {

struct Item;

struct ActionsArgs {
	const style::IconButton &st;
	int maxActions = 0;
	int maxStep = 0;
	Transition transition;
	rpl::producer<std::vector<ActionBarItem>> items;
	ActionBar **bind = nullptr;
};

[[nodiscard]] Item Actions(not_null<RpWidget*> parent, ActionsArgs args);

} // namespace Declarative
} // namespace Ui
