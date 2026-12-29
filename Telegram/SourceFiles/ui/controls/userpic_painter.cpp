/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "ui/controls/userpic_painter.h"

#include "data/data_changes.h"
#include "data/data_peer.h"
#include "main/main_session.h"

#include "styles/style_userpic_button.h"

#include <QtGui/QPainter>
#include <QtWidgets/QWidget>

namespace Ui {

UserpicPainter::UserpicPainter(
	not_null<QWidget*> owner,
	not_null<PeerData*> peer,
	const style::UserpicButton &st,
	PeerUserpicShape shape)
: _owner(owner)
, _peer(peer)
, _st(st)
, _shape(shape) {
	refresh();
	_peer->session().changes().peerUpdates(
		_peer,
		Data::PeerUpdate::Flag::Photo
	) | rpl::on_next([=] { refresh(); }, _lifetime);
}

not_null<PeerData*> UserpicPainter::peer() const {
	return _peer;
}

void UserpicPainter::refresh() {
	_waiting.destroy();
	_appearance.stop();
	if (!_view.cached.isNull()) {
		_previous = std::move(_view.cached);
	}
	_view = _peer->createUserpicView();
	if (PeerUserpicLoading(_view)) {
		_peer->session().downloaderTaskFinished(
		) | rpl::on_next([=] {
			if (!PeerUserpicLoading(_view)) {
				_waiting.destroy();
				ready();
			}
		}, _waiting);
	} else if (!_previous.isNull()) {
		ready();
	}
}

void UserpicPainter::ready() {
	_appearance.start([=] { _owner->update(); }, 0., 1., _st.duration);
	_appearance.setFinishedCallback([=] { _previous = QImage(); });
	_owner->update();
}

void UserpicPainter::paint(QPainter &p, QRect rect) {
	const auto size = _st.photoSize;
	const auto position = _st.photoPosition;
	const auto x = (position.x() < 0)
		? (rect.width() - size) / 2
		: position.x();
	const auto y = (position.y() < 0)
		? (rect.height() - size) / 2
		: position.y();
	const auto target = QRect(
		rect.topLeft() + QPoint(x, y),
		QSize(size, size));
	if (!_previous.isNull()) {
		p.drawImage(target, _previous);
	}
	if (_waiting) {
		return;
	}
	const auto opacity = p.opacity();
	const auto animating = _appearance.animating();
	if (animating) {
		p.setOpacity(opacity * _appearance.value(1.));
	}
	if (_view.cached.isNull()) {
		_peer->paintUserpic(
			p,
			_view,
			{ .position = target.topLeft(), .size = size, .shape = _shape });
	} else {
		p.drawImage(target, _view.cached);
	}
	if (animating) {
		p.setOpacity(opacity);
	}
}

} // namespace Ui
