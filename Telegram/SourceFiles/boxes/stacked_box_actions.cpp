/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "boxes/stacked_box_actions.h"

#include "ui/layers/generic_box.h"
#include "ui/widgets/buttons.h"
#include "ui/vertical_list.h"

#include "styles/style_boxes.h"
#include "styles/style_layers.h"

namespace Ui {

StackedBoxActions::StackedBoxActions(
	not_null<GenericBox*> box,
	const style::Box &style)
: StackedBoxActions(box->verticalLayout()) {
	box->setStyle(style);
}

StackedBoxActions::StackedBoxActions(
	not_null<VerticalLayout*> layout,
	QMargins padding,
	int spacing)
: _layout(layout)
, _padding(padding)
, _spacing(spacing) {
}

not_null<RoundButton*> StackedBoxActions::add(
		rpl::producer<QString> text,
		const style::RoundButton &style) {
	if (!_empty) {
		AddSkip(_layout, _spacing);
	}
	_empty = false;
	const auto button = _layout->add(
		object_ptr<RoundButton>(_layout, std::move(text), style),
		_padding,
		style::al_justify);
	button->setFullRadius(true);
	const auto layout = _layout;
	const auto inset = _padding.left()
		+ _padding.right()
		+ style.padding.left()
		+ style.padding.right();
	layout->widthValue() | rpl::on_next([=] {
		const auto width = layout->widthNoMargins() - inset;
		if (width > 0) {
			button->setFullWidth(width);
		}
	}, button->lifetime());
	return button;
}

} // namespace Ui
