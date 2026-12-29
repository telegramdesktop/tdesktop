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

QPoint UserpicPosition(const style::UserpicButton &st, QSize size) {
	const auto position = st.photoPosition;
	const auto x = (position.x() < 0)
		? (size.width() - st.photoSize) / 2
		: position.x();
	const auto y = (position.y() < 0)
		? (size.height() - st.photoSize) / 2
		: position.y();
	return { x, y };
}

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
	const auto pending = bool(_waiting);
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
				ready(true);
			}
		}, _waiting);
	} else {
		ready(pending || !_previous.isNull());
	}
}

void UserpicPainter::ready(bool animate) {
	_peer->prepareUserpic(_view, _st.photoSize, _shape);
	_view.cached.setDevicePixelRatio(style::DevicePixelRatio());
	if (!animate) {
		return;
	}
	if (_previous == _view.cached) {
		_previous = QImage();
		_owner->update();
		return;
	}
	_appearance.start([=] { _owner->update(); }, 0., 1., _st.duration);
	_appearance.setFinishedCallback([=] { _previous = QImage(); });
	_owner->update();
}

void UserpicPainter::paint(QPainter &p, QRect rect) {
	auto position = UserpicPosition(_st, rect.size());
	if (style::RightToLeft()) {
		position.setX(rect.width() - position.x() - _st.photoSize);
	}
	position += rect.topLeft();
	if (!_appearance.animating() && !_waiting) {
		p.drawImage(position, _view.cached);
		return;
	}
	p.drawImage(position, _previous);
	if (!_waiting) {
		const auto opacity = p.opacity();
		p.setOpacity(opacity * _appearance.value(1.));
		p.drawImage(position, _view.cached);
		p.setOpacity(opacity);
	}
}

} // namespace Ui
