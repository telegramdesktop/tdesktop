/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/media/history_view_video_message_seek.h"

#include "history/view/media/history_view_video_message_line.h"
#include "ui/chat/chat_style.h"
#include "ui/arc_angles.h"
#include "ui/painter.h"
#include "ui/rect.h"

#include "styles/style_chat.h"

#include <QtGui/QPainterPathStroker>

namespace HistoryView {
namespace {

constexpr auto kShowDuration = crl::time(220);
constexpr auto kHideDuration = crl::time(150);
constexpr auto kGrabDuration = crl::time(150);
constexpr auto kGhostDuration = crl::time(150);
constexpr auto kTrackOpacity = 0.2;
constexpr auto kShadowInnerStop = 0.7;
constexpr auto kGhostJump = 0.9;

[[nodiscard]] QRadialGradient EdgeGradient(
		const QRectF &area,
		float64 ramp,
		QColor color) {
	const auto radius = area.width() / 2.;
	const auto inner = anim::with_alpha(
		color,
		std::max(1. - radius / ramp, 0.));
	auto result = QRadialGradient(area.center(), radius);
	result.setColorAt(std::max(1. - ramp / radius, 0.), inner);
	result.setColorAt(1., color);
	return result;
}

} // namespace

VideoMessageSeek::VideoMessageSeek(Fn<void()> repaint)
: _repaint(std::move(repaint)) {
}

void VideoMessageSeek::setProgress(float64 progress) {
	_progress = progress;
}

void VideoMessageSeek::setDraggedProgress(float64 progress) {
	if (_progress == progress) {
		return;
	} else if (std::abs(progress - _progress) > kGhostJump) {
		_ghostProgress = _progress;
		_ghostAnimation.start(_repaint, 1., 0., kGhostDuration);
	}
	_progress = progress;
}

void VideoMessageSeek::setGrabbed(bool grabbed) {
	_grabAnimation.start(
		_repaint,
		grabbed ? 0. : 1.,
		grabbed ? 1. : 0.,
		kGrabDuration);
}

bool VideoMessageSeek::paired() const {
	return _drawn && !_outline;
}

void VideoMessageSeek::updateDrawn(const VideoMessageDrawn *drawn) {
	if (drawn ? (_drawn && *_drawn == *drawn) : !_drawn) {
		return;
	}
	_shadow = QImage();
	if (!drawn) {
		_drawn = nullptr;
	} else if (_drawn) {
		*_drawn = *drawn;
	} else {
		_drawn = std::make_unique<VideoMessageDrawn>(*drawn);
	}
	_outline = _drawn ? _drawn->singleOutline() : nullptr;
}

bool VideoMessageSeek::grabPoint(QRect rthumb, QPoint point) const {
	const auto half = rthumb.width() / 2.;
	const auto band = float64(st::historyVideoMessageSeekGrabBand);
	if (half <= band) {
		return false;
	} else if (paired()) {
		const auto inset = float64(st::historyVideoMessageSeekInset);
		auto stroker = QPainterPathStroker();
		stroker.setWidth(2. * (band - inset));
		stroker.setCapStyle(Qt::RoundCap);
		stroker.setJoinStyle(Qt::RoundJoin);
		const auto line = VideoMessageJointLine(*_drawn, rthumb, inset);
		return VideoMessageDrawnPath(*_drawn, rthumb).contains(point)
			&& stroker.createStroke(line).contains(point);
	}
	const auto center = rthumb.center();
	const auto dx = float64(point.x() - center.x());
	const auto dy = float64(point.y() - center.y());
	const auto distance = sqrt(dx * dx + dy * dy);
	const auto radius = _outline
		? VideoMessageOutlineRadius(*_outline, rthumb, atan2(-dy, dx))
		: half;
	return (radius > band)
		&& (distance >= radius - band)
		&& (distance <= radius);
}

float64 VideoMessageSeek::draggedProgress(
		QRect rthumb,
		QPointF offset,
		float64 progress) const {
	if (!paired()) {
		return progress;
	}
	const auto inset = float64(st::historyVideoMessageSeekInset);
	return VideoMessageJointDragged(
		VideoMessageJointLine(*_drawn, rthumb, inset),
		QRectF(rthumb).center(),
		offset,
		progress,
		inset / 2.);
}

void VideoMessageSeek::paint(
		QPainter &p,
		const Ui::ChatPaintContext &context,
		QRect rthumb,
		bool shown,
		bool seeking,
		float64 playback,
		bool inTTLViewer,
		const VideoMessageDrawn *drawn) {
	updateDrawn(drawn);
	const auto st = context.st;
	if (_shown != shown) {
		_shown = shown;
		_shownAnimation.start(
			_repaint,
			shown ? 0. : 1.,
			shown ? 1. : 0.,
			shown ? kShowDuration : kHideDuration,
			shown ? anim::easeOutBack : anim::linear);
	}
	const auto amount = _shownAnimation.value(shown ? 1. : 0.);
	const auto value = (seeking || (playback < 0. && amount > 0.))
		? _progress
		: (playback < 0.)
		? 0.
		: playback;
	if (value <= 0. && amount <= 0.) {
		return;
	}
	auto hq = PainterHighQualityEnabler(p);
	const auto opacity = std::clamp(amount, 0., 1.);
	const auto outline = _outline;
	const auto pair = paired();
	if (pair) {
		p.save();
		p.setClipPath(
			VideoMessageDrawnPath(*drawn, rthumb),
			Qt::IntersectClip);
	}
	if (opacity > 0.) {
		if (outline) {
			p.save();
			p.setClipPath(
				VideoMessageOutline(*outline, rthumb),
				Qt::IntersectClip);
			paintShadow(p, rthumb, opacity);
			p.restore();
		} else {
			paintShadow(p, rthumb, opacity);
		}
	}
	auto pen = st->historyVideoMessageProgressFg()->p;
	const auto was = p.pen();
	const auto normalLine = float64(st::radialLine);
	const auto seekLine = float64(st::historyVideoMessageSeekLine);
	pen.setWidthF(normalLine + (seekLine - normalLine) * opacity);
	pen.setCapStyle(Qt::RoundCap);
	p.setPen(pen);

	const auto from = arc::kQuarterLength;
	const auto normalInset = 1.5 * st::radialLine;
	const auto seekInset = st::historyVideoMessageSeekInset;
	const auto stepInside = normalInset
		+ (seekInset - normalInset) * amount;
	const auto arcRect = QRectF(rthumb) - Margins(stepInside);
	const auto line = pair
		? VideoMessageJointLine(*drawn, rthumb, stepInside)
		: QPainterPath();
	const auto strokeOutline = [&](float64 turns) {
		p.strokePath(
			VideoMessageOutline(*outline, rthumb, stepInside, turns),
			pen);
	};
	if (opacity > 0.) {
		p.setOpacity(kTrackOpacity * opacity);
		if (outline) {
			strokeOutline(1.);
		} else if (pair) {
			p.strokePath(line, pen);
		} else {
			p.drawArc(arcRect, 0, arc::kFullLength);
		}
	}
	const auto paintArc = [&](float64 progress, float64 alpha) {
		p.setOpacity(st::historyVideoMessageProgressOpacity * alpha);
		const auto turns = inTTLViewer ? (1. - progress) : -progress;
		auto end = std::optional<QPointF>();
		if (outline) {
			strokeOutline(turns);
		} else if (pair) {
			const auto cut = VideoMessageJointProgress(
				line,
				QRectF(rthumb).center(),
				progress,
				inTTLViewer);
			p.strokePath(cut.path, pen);
			end = cut.end;
		} else {
			p.drawArc(arcRect, from, std::round(arc::kFullLength * turns));
		}
		return end;
	};
	const auto ghost = _ghostAnimation.value(0.);
	const auto end = paintArc(value, 1. - ghost);
	if (ghost > 0.) {
		paintArc(_ghostProgress, ghost);
	}
	if (pair) {
		p.restore();
	}
	if (opacity > 0. && (!pair || end)) {
		const auto grabbed = _grabAnimation.value(seeking ? 1. : 0.);
		const auto minSize = float64(st::historyVideoMessageSeekDotSizeMin);
		const auto fullSize = float64(st::historyVideoMessageSeekDotSize);
		const auto grabSize = float64(
			st::historyVideoMessageSeekDotSizeGrabbed);
		const auto dotSize = minSize
			+ (fullSize - minSize) * amount
			+ (grabSize - fullSize) * grabbed;
		const auto angle = M_PI / 2. - value * 2. * M_PI;
		const auto radius = arcRect.width() / 2.;
		const auto center = arcRect.center();
		const auto dot = end
			? *end
			: outline
			? VideoMessageOutlinePoint(*outline, rthumb, stepInside, angle)
			: QPointF(
				center.x() + radius * cos(angle),
				center.y() - radius * sin(angle));
		p.setOpacity(opacity);
		p.setPen(Qt::NoPen);
		p.setBrush(st->historyVideoMessageProgressFg());
		p.drawEllipse(dot, dotSize / 2., dotSize / 2.);
	}
	p.setBrush(Qt::NoBrush);
	p.setPen(was);
	p.setOpacity(1.);
}

void VideoMessageSeek::validateShadow(QSize size) const {
	const auto full = size * style::DevicePixelRatio();
	if (_shadow.size() == full) {
		return;
	}
	_shadow = QImage(full, QImage::Format_ARGB32_Premultiplied);
	_shadow.fill(Qt::transparent);

	auto q = QPainter(&_shadow);
	auto hq = PainterHighQualityEnabler(q);
	const auto rect = QRectF(QPointF(), QSizeF(full));
	const auto edge = anim::with_alpha(
		QColor(0, 0, 0),
		st::historyVideoMessageSeekShadowOpacity);
	if (paired()) {
		const auto ramp = (1. - kShadowInnerStop) * rect.width() / 2.;
		const auto &[first, second] = _drawn->pictures;
		q.fillRect(
			rect,
			EdgeGradient(VideoMessagePictureBox(first, rect), ramp, edge));
		q.setCompositionMode(QPainter::CompositionMode_DestinationIn);
		q.fillRect(
			rect,
			EdgeGradient(
				VideoMessagePictureBox(second, rect),
				ramp,
				QColor(0, 0, 0)));
		return;
	}
	auto gradient = QRadialGradient(rect.center(), full.width() / 2.);
	gradient.setColorAt(0., Qt::transparent);
	gradient.setColorAt(kShadowInnerStop, Qt::transparent);
	gradient.setColorAt(1., edge);
	q.setPen(Qt::NoPen);
	q.setBrush(gradient);
	q.drawEllipse(rect);
}

void VideoMessageSeek::paintShadow(
		QPainter &p,
		QRect rthumb,
		float64 shown) const {
	const auto side = std::min(rthumb.width(), st::maxVideoMessageSize);
	validateShadow(QSize(side, side));
	p.setOpacity(shown);
	p.drawImage(rthumb, _shadow);
	p.setOpacity(1.);
}

void VideoMessageSeek::unloadHeavyPart() {
	_shadow = QImage();
	_drawn = nullptr;
	_outline = nullptr;
}

} // namespace HistoryView
