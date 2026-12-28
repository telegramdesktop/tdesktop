/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/unique_qptr.h"
#include "ui/effects/animations.h"
#include "ui/search_field_controller.h"

namespace Ui {
class CrossButton;
class IconButton;
class InputField;
class ScrollArea;
} // namespace Ui

namespace Settings {

void PaintSidebarCard(not_null<Ui::RpWidget*> wrap);
void RoundSidebarResults(
	not_null<Ui::ScrollArea*> scroll,
	not_null<Ui::RpWidget*> results);

class SidebarSearch final : public Ui::RpWidget {
public:
	SidebarSearch(
		not_null<Ui::RpWidget*> parent,
		Fn<void()> open,
		Fn<void()> back);

	[[nodiscard]] Ui::SearchFieldController *controller();
	[[nodiscard]] Ui::InputField *field() const;
	[[nodiscard]] Ui::IconButton *menu() const;
	void saveList();
	void setSearching(bool searching);

private:
	void updateControls();

	Ui::SearchFieldController _controller{ QString() };
	Ui::InputField *const _field;
	Ui::IconButton *const _back;
	Ui::IconButton *const _menu;
	Ui::CrossButton *const _clear;
	base::unique_qptr<Ui::RpWidget> _previous;
	Ui::Animations::Simple _animation;
	bool _searching = false;

};

} // namespace Settings
