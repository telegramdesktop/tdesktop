/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "ui/controls/userpic.h"

#include "data/data_peer.h"
#include "ui/empty_userpic.h"

#include "styles/style_userpic_button.h"

#include <QtGui/QPainter>

namespace Ui {

Userpic::Userpic(
	QWidget *parent,
	not_null<PeerData*> peer,
	const style::UserpicButton &st,
	PeerUserpicShape shape,
	Mode mode)
: RpWidget(parent)
, _st(st) {
	setAttribute(Qt::WA_TransparentForMouseEvents);
	resize(st.size);
	setNaturalWidth(st.size.width());
	if (mode == Mode::SavedMessages && peer->isSelf()) {
		_icon = EmptyUserpic::PaintSavedMessages;
	} else if (mode == Mode::SavedMessages && peer->isRepliesChat()) {
		_icon = EmptyUserpic::PaintRepliesMessages;
	} else if (mode == Mode::MyNotes && peer->isSelf()) {
		_icon = EmptyUserpic::PaintMyNotes;
	} else if (mode == Mode::MyNotes && peer->isSavedHiddenAuthor()) {
		_icon = EmptyUserpic::PaintHiddenAuthor;
	} else {
		_painter.emplace(this, peer, st, shape);
	}
}

void Userpic::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	if (_icon) {
		const auto pos = UserpicPosition(_st, size());
		_icon(p, pos.x(), pos.y(), width(), _st.photoSize);
	} else {
		_painter->paint(p, rect());
	}
}

} // namespace Ui
