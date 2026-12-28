/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "info/info_settings_transition.h"

#include "info/info_layer_widget.h"
#include "ui/painter.h"
#include "ui/ui_utility.h"

namespace Info {
namespace {

constexpr auto kDuration = crl::time(320);

} // namespace

SettingsTransition::SettingsTransition(
	not_null<LayerWidget*> layer,
	QRect content)
: RpWidget(layer)
, _layer(layer)
, _start(layer->geometry())
, _startContent(content)
, _frame(Ui::GrabWidget(layer))
, _animation([=] { layer->parentResized(); }) {
	setAttribute(Qt::WA_TransparentForMouseEvents);
}

void SettingsTransition::start(bool fromLeft, int inset) {
	_targetInset = inset;
	_fromLeft = fromLeft;
	_layer->sizeValue() | rpl::on_next([=](QSize size) {
		resize(size);
	}, lifetime());
	raise();
	show();
	_animation.start();
	_started = _animation.started();
}

bool SettingsTransition::advance() {
	const auto elapsed = crl::now() - _started;
	const auto duration = kDuration * anim::SlowMultiplier();
	if (elapsed >= duration || anim::Disabled()) {
		return false;
	}
	_progress = anim::sineInOut(1., elapsed / float64(duration));
	update();
	return true;
}

int SettingsTransition::widthFor(int target) const {
	return anim::interpolate(_start.width(), target, _progress);
}

int SettingsTransition::heightFor(int target) const {
	return anim::interpolate(_start.height(), target, _progress);
}

int SettingsTransition::contentHeightFor(int target) const {
	return anim::interpolate(_startContent.height(), target, _progress);
}

int SettingsTransition::topFor(int target) const {
	return anim::interpolate(_start.top(), target, _progress);
}

QPoint SettingsTransition::offset(int width, int target) const {
	const auto start = _startContent.y();
	const auto y = anim::interpolate(start, _targetInset, _progress)
		- _targetInset;
	return { _fromLeft ? 0 : width - target - y, y };
}

void SettingsTransition::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	p.setOpacity(1. - _progress);
	const auto shift = _targetInset - _startContent.y();
	const auto position = offset(width(), _start.width())
		+ QPoint(_fromLeft ? 0 : -shift, shift);
	p.drawPixmap(position, _frame);
}

} // namespace Info
