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
#include "ui/controls/userpic_transition.h"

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

UserpicPainter::~UserpicPainter() = default;

not_null<PeerData*> UserpicPainter::peer() const {
	return _peer;
}

void UserpicPainter::refresh() {
	const auto pending = bool(_waiting);
	_waiting.destroy();
	if (!_view.cached.isNull()) {
		auto previous = UserpicTransition::Capture(
			_transition.get(),
			_view.cached,
			_appearance.value(1.));
		_appearance.stop();
		_transition = std::make_unique<UserpicTransition>(
			std::move(previous));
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
		ready(pending || _transition != nullptr);
	}
}

void UserpicPainter::ready(bool animate) {
	_peer->prepareUserpic(_view, _st.photoSize, _shape);
	_view.cached.setDevicePixelRatio(style::DevicePixelRatio());
	if (!animate) {
		return;
	}
	if (_transition && _transition->frame(0.) == _view.cached) {
		_transition = nullptr;
		_owner->update();
		return;
	}
	if (_transition) {
		_transition->start(_view.cached);
	}
	_appearance.start([=] { _owner->update(); }, 0., 1., _st.duration);
	_appearance.setFinishedCallback([=] { _transition = nullptr; });
	_owner->update();
}

void UserpicPainter::paint(QPainter &p, QRect rect) {
	auto position = rect.topLeft();
	if (rect.width() != _st.photoSize
		|| rect.height() != _st.photoSize
		|| _st.photoPosition.x() > 0
		|| _st.photoPosition.y() > 0) {
		auto offset = UserpicPosition(_st, rect.size());
		if (style::RightToLeft()) {
			offset.setX(rect.width() - offset.x() - _st.photoSize);
		}
		position += offset;
	}
	if (!_appearance.animating() && !_waiting) {
		p.drawImage(position, _view.cached);
		return;
	}
	if (_transition) {
		p.drawImage(position, _transition->frame(_appearance.value(1.)));
		if (_transition->watercolor()) {
			return;
		}
	}
	if (!_waiting) {
		const auto opacity = p.opacity();
		p.setOpacity(opacity * _appearance.value(1.));
		p.drawImage(position, _view.cached);
		p.setOpacity(opacity);
	}
}

} // namespace Ui
