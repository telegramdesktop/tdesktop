/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "ui/effects/animations.h"
#include "ui/userpic_view.h"

class PeerData;

namespace style {
struct UserpicButton;
} // namespace style

namespace Ui {

class UserpicTransition;

[[nodiscard]] QPoint UserpicPosition(
	const style::UserpicButton &st,
	QSize size);

class UserpicPainter final {
public:
	UserpicPainter(
		not_null<QWidget*> owner,
		not_null<PeerData*> peer,
		const style::UserpicButton &st,
		PeerUserpicShape shape = PeerUserpicShape::Auto);
	~UserpicPainter();

	[[nodiscard]] not_null<PeerData*> peer() const;
	void paint(QPainter &p, QRect rect);

private:
	void refresh();
	void ready(bool animate);

	const not_null<QWidget*> _owner;
	const not_null<PeerData*> _peer;
	const style::UserpicButton &_st;
	const PeerUserpicShape _shape;
	PeerUserpicView _view;
	std::unique_ptr<UserpicTransition> _transition;
	Animations::Simple _appearance;
	rpl::lifetime _waiting;
	rpl::lifetime _lifetime;

};

} // namespace Ui
