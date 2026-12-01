/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "calls/calls_volume_slider.h"

#include "lang/lang_keys.h"
#include "ui/painter.h"
#include "styles/style_basic.h"
#include "styles/style_calls.h"

#include <QtGui/QPainter>
#include <QtGui/QMouseEvent>
#include <QtGui/QWheelEvent>
#include <algorithm>
#include <cmath>

namespace Calls {

CallVolumeSlider::CallVolumeSlider(QWidget *parent)
: Ui::RpWidget(parent) {
	setMouseTracking(true);
}

void CallVolumeSlider::setVolume(int volume) {
	const auto clamped = std::clamp(volume, 0, 200);
	if (_volume == clamped) {
		return;
	}
	_volume = clamped;
	update();
}

int CallVolumeSlider::volume() const {
	return _volume;
}

void CallVolumeSlider::setVolumeChangedCallback(Fn<void(int)> callback) {
	_callback = std::move(callback);
}

void CallVolumeSlider::updateFromPos(const QPoint &pos) {
	const auto trackTop = float(st::callVolumeSlider.trackSkip);
	const auto trackBottom = height() - trackTop;
	const auto trackHeight = trackBottom - trackTop;
	if (trackHeight <= 0.0f) {
		return;
	}

	const auto ratio = std::clamp((trackBottom - pos.y()) / trackHeight, 0.0f, 1.0f);
	auto newVol = static_cast<int>(std::round(ratio * 200.0f));

	if (newVol >= 97 && newVol <= 103) {
		newVol = 100;
	}
	newVol = std::clamp(newVol, 0, 200);

	if (_volume != newVol) {
		_volume = newVol;
		update();
		if (_callback) {
			_callback(_volume);
		}
	}
}

void CallVolumeSlider::paintEvent(QPaintEvent *e) {
	Painter p(this);
	p.setRenderHint(QPainter::Antialiasing);

	const auto w = width();
	const auto h = height();
	const auto trackWidth = float(st::callVolumeSlider.trackWidth);
	const auto trackLeft = (w - trackWidth) / 2.0f;
	const auto trackTop = float(st::callVolumeSlider.trackSkip);
	const auto trackBottom = h - trackTop;
	const auto trackHeight = trackBottom - trackTop;
	if (trackHeight <= 0.0f) {
		return;
	}

	const auto trackRect = QRectF(trackLeft, trackTop, trackWidth, trackHeight);
	const auto cornerRadius = trackWidth / 2.0f;

	p.setPen(Qt::NoPen);
	p.setBrush(_hovered
		? st::callVolumeSlider.trackBgOver
		: st::callVolumeSlider.trackBg);
	p.drawRoundedRect(trackRect, cornerRadius, cornerRadius);

	const auto midY = trackTop + trackHeight / 2.0f;
	p.setPen(QPen(st::callVolumeSlider.notchFg, 1.5f));
	p.drawLine(QPointF(trackLeft - 2.0f, midY), QPointF(trackLeft + trackWidth + 2.0f, midY));

	const auto fillRatio = std::clamp(_volume / 200.0f, 0.0f, 1.0f);
	const auto fillHeight = trackHeight * fillRatio;
	const auto fillTop = trackBottom - fillHeight;

	if (_volume > 0) {
		QPainterPath clipPath;
		clipPath.addRoundedRect(trackRect, cornerRadius, cornerRadius);
		p.save();
		p.setClipPath(clipPath);

		if (_volume <= 100) {
			p.fillRect(QRectF(trackLeft, fillTop, trackWidth, fillHeight), st::callVolumeSlider.fillFg);
		} else {
			p.fillRect(QRectF(trackLeft, midY, trackWidth, trackBottom - midY), st::callVolumeSlider.fillFg);
			p.fillRect(QRectF(trackLeft, fillTop, trackWidth, midY - fillTop), st::callVolumeSlider.boostFg);
		}
		p.restore();
	}

	const auto thumbRadius = st::callVolumeSlider.thumbSize / 2.0f;
	p.setPen(st::callVolumeSlider.thumbBorder);
	p.setBrush(st::callVolumeSlider.thumbBg);
	p.drawEllipse(QPointF(w / 2.0f, fillTop), thumbRadius, thumbRadius);

	p.setFont(st::semiboldFont);
	p.setPen(st::callVolumeSlider.textFg);
	const auto label = (_volume == 0)
		? tr::lng_call_mute_audio(tr::now)
		: (QString::number(_volume) + u"%"_q);
	p.drawText(QRect(0, 0, w, st::callVolumeSlider.trackSkip), Qt::AlignCenter, label);

	const auto &icon = st::callVolumeSlider.icon;
	const auto iconX = (w - icon.width()) / 2;
	const auto iconY = h - st::callVolumeSlider.trackSkip
		+ (st::callVolumeSlider.trackSkip - icon.height()) / 2;
	icon.paint(p, iconX, iconY, w);
	if (_volume == 0) {
		p.setPen(QPen(st::callVolumeSlider.textFg, 2.0f));
		p.drawLine(
			iconX,
			iconY,
			iconX + icon.width(),
			iconY + icon.height());
	}
}

void CallVolumeSlider::mousePressEvent(QMouseEvent *e) {
	if (e->button() == Qt::LeftButton) {
		_dragging = true;
		updateFromPos(e->pos());
	}
}

void CallVolumeSlider::mouseMoveEvent(QMouseEvent *e) {
	if (_dragging) {
		updateFromPos(e->pos());
	}
}

void CallVolumeSlider::mouseReleaseEvent(QMouseEvent *e) {
	if (e->button() == Qt::LeftButton) {
		_dragging = false;
	}
}

void CallVolumeSlider::mouseDoubleClickEvent(QMouseEvent *e) {
	if (e->button() == Qt::LeftButton) {
		setVolume(100);
		if (_callback) {
			_callback(100);
		}
	}
}

void CallVolumeSlider::wheelEvent(QWheelEvent *e) {
	const auto numDegrees = e->angleDelta().y();
	if (numDegrees == 0) {
		return;
	}
	const auto step = (numDegrees > 0) ? 5 : -5;
	auto newVol = _volume + step;
	if (newVol >= 96 && newVol <= 104) {
		newVol = 100;
	}
	newVol = std::clamp(newVol, 0, 200);
	if (_volume != newVol) {
		_volume = newVol;
		update();
		if (_callback) {
			_callback(_volume);
		}
	}
}

void CallVolumeSlider::enterEventHook(QEnterEvent *e) {
	_hovered = true;
	update();
}

void CallVolumeSlider::leaveEventHook(QEvent *e) {
	_hovered = false;
	update();
}

} // namespace Calls
