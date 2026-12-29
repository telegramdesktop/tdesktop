/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "ui/controls/userpic_painter.h"
#include "ui/rp_widget.h"

namespace Ui {

class Userpic final : public RpWidget {
public:
	enum class Mode {
		Peer,
		SavedMessages,
		MyNotes,
	};

	Userpic(
		QWidget *parent,
		not_null<PeerData*> peer,
		const style::UserpicButton &st,
		PeerUserpicShape shape = PeerUserpicShape::Auto,
		Mode mode = Mode::Peer);

private:
	void paintEvent(QPaintEvent *e) override;

	using PaintIcon = void (*)(QPainter&, int, int, int, int);
	const style::UserpicButton &_st;
	PaintIcon _icon = nullptr;
	std::optional<UserpicPainter> _painter;

};

} // namespace Ui
