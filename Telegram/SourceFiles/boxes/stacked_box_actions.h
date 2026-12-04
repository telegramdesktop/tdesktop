/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include <QtCore/QMargins>

namespace style {
struct Box;
struct RoundButton;
} // namespace style

namespace st {
extern const QMargins &boxRowPadding;
extern const int &defaultVerticalListSkip;
extern const style::Box &stackedActionsBox;
extern const style::RoundButton &defaultLightButton;
} // namespace st

namespace Ui {

class GenericBox;
class RoundButton;
class VerticalLayout;

class StackedBoxActions final {
public:
	explicit StackedBoxActions(
		not_null<GenericBox*> box,
		const style::Box &style = st::stackedActionsBox);
	explicit StackedBoxActions(
		not_null<VerticalLayout*> layout,
		QMargins padding = st::boxRowPadding,
		int spacing = st::defaultVerticalListSkip);

	[[nodiscard]] not_null<RoundButton*> add(
		rpl::producer<QString> text,
		const style::RoundButton &style = st::defaultLightButton);

private:
	const not_null<VerticalLayout*> _layout;
	const QMargins _padding;
	const int _spacing;
	bool _empty = true;

};

} // namespace Ui
