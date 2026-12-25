/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "ui/widgets/animated_grid.h"

#include "ui/widgets/scroll_area.h"
#include "ui/painter.h"
#include "ui/qt_object_factory.h"
#include "ui/rect.h"

#include "styles/style_layers.h"

#include <QtCore/QEasingCurve>
#include <QtGui/QMouseEvent>

namespace Ui {

struct GridCellMotion {
	QTransform transform;
	float64 opacity = 1.;
};

namespace {

constexpr auto kDuration = crl::time(560);
constexpr auto kFadeIn = 0.22;
constexpr auto kStagger = 0.06;

float64 FadeProgress(float64 elapsed, bool opening, bool incoming) {
	const auto duration = (opening && incoming) ? kFadeIn : 0.15;
	return std::clamp(elapsed / duration, 0., 1.);
}

float64 SpringRemaining(float64 time, float64 ratio) {
	const auto frequency = std::sqrt(420.);
	const auto decay = ratio * frequency;
	const auto wave = frequency * std::sqrt(1. - ratio * ratio);
	return std::exp(-decay * time)
		* (std::cos(wave * time) + decay / wave * std::sin(wave * time));
}

[[nodiscard]] GridCellMotion CellMotion(
		QRect cell,
		QPoint pivot,
		QRect viewport,
		float64 progress,
		bool opening,
		bool incoming) {
	const auto center = rect::center(cell);
	const auto offset = QPointF(center - pivot);
	const auto elapsed = progress * kDuration / 1000.;
	auto shift = QPointF();
	auto scale = 1.;
	auto alpha = 1.;
	if (incoming) {
		const auto near = pivot - viewport.topLeft();
		const auto far = QPoint(viewport.width(), viewport.height()) - near;
		const auto longest = std::hypot(
			std::max(std::abs(near.x()), std::abs(far.x())),
			std::max(std::abs(near.y()), std::abs(far.y())));
		const auto length = std::hypot(offset.x(), offset.y());
		const auto fraction = std::min(1., length / std::max(1., longest));
		const auto delay = (opening ? fraction : 1. - fraction) * kStagger;
		const auto t = std::max(0., elapsed - delay);
		shift = offset * ((opening ? -1. : 2.8) * SpringRemaining(t, 0.82));
		scale += (opening ? -0.8 : 0.35) * SpringRemaining(t, 0.66);
		alpha = FadeProgress(t, opening, true);
	} else {
		static const auto curve = [] {
			auto value = QEasingCurve(QEasingCurve::BezierSpline);
			value.addCubicBezierSegment({ .5, 0. }, { .9, .55 }, { 1., 1. });
			return value;
		}();
		const auto t = curve.valueForProgress(std::min(1., elapsed / 0.32));
		shift = offset * ((opening ? 2.8 : -1.) * t);
		scale += (opening ? 0.35 : -0.8) * t;
		alpha = 1. - FadeProgress(elapsed, opening, false);
	}
	const auto position = QPointF(center) + shift;
	auto transform = QTransform();
	transform.translate(position.x(), position.y());
	transform.scale(scale, scale);
	transform.translate(-center.x(), -center.y());
	return { .transform = transform, .opacity = alpha };
}

void ApplyMotion(QPainter &p, const GridCellMotion &motion) {
	p.setTransform(motion.transform, true);
	p.setOpacity(p.opacity() * motion.opacity);
}

} // namespace

AnimatedGrid::AnimatedGrid(
	QWidget *parent,
	bool list,
	int top,
	Fn<void()> closing)
: RpWidget(parent)
, _scroll(CreateChild<ScrollArea>(this, st::boxScroll))
, _canvas(_scroll->setOwnedWidget(object_ptr<RpWidget>(this)))
, _list(list)
, _top(top)
, _onClosing(std::move(closing)) {
	_canvas->setMouseTracking(true);
	_canvas->installEventFilter(this);
	_canvas->paintOn([=](QPainter &p) {
		const auto clip = rect().translated(0, _scroll->scrollTop());
		paintCells(p, clip);
	});
	paintOn([=](QPainter &p) {
		p.save();
		p.setOpacity(_progress);
		p.fillRect(rect().adjusted(0, _headerHeight, 0, 0), st::boxBg);
		if (_headerHeight) {
			const auto elapsed = motionProgress() * kDuration / 1000.;
			const auto fade = FadeProgress(
				elapsed,
				!_returnFrom,
				_returnFrom > 0.);
			const auto visible = _returnFrom ? fade : 1. - fade;
			p.setOpacity(1. - visible * (1. - _progress));
			p.fillRect(0, 0, width(), _headerHeight, st::boxBg);
		}
		p.restore();
	});
}

AnimatedGrid *AnimatedGrid::childGrid() const {
	return nullptr;
}

float64 AnimatedGrid::motionProgress() const {
	return _returnFrom ? 1. - _progress / _returnFrom : _progress;
}

void AnimatedGrid::transformParentCell(
		QPainter &p,
		not_null<QWidget*> grid,
		QRect cell) {
	_paintedParentProgress = _list ? _progress : motionProgress();
	ApplyMotion(p, parentMotion(grid, cell));
}

QPoint AnimatedGrid::parentCellPoint(
		not_null<QWidget*> grid,
		QRect cell,
		QPoint point) const {
	return parentMotion(grid, cell).transform.inverted().map(point);
}

GridCellMotion AnimatedGrid::parentMotion(
		not_null<QWidget*> grid,
		QRect cell) const {
	const auto progress = _paintedParentProgress;
	if (_list) {
		return {
			.transform = QTransform::fromTranslate(
				-width() * 0.3 * progress,
				0),
		};
	}
	const auto pivot = grid->mapFromGlobal(mapToGlobal(_anchor));
	const auto topLeft = grid->mapFromGlobal(mapToGlobal(QPoint()));
	return CellMotion(
		cell,
		pivot,
		QRect(topLeft, size()),
		progress,
		!_returnFrom,
		_returnFrom > 0.);
}

void AnimatedGrid::setHeaderHeight(int height) {
	if (_headerHeight != height) {
		_headerHeight = height;
		update();
	}
}

void AnimatedGrid::prepareOpen(
		Fn<QPoint()> globalAnchor,
		Fn<void()> updateParent) {
	_globalAnchor = std::move(globalAnchor);
	_updateParent = std::move(updateParent);
	_scroll->hide();
	show();
	raise();
}

void AnimatedGrid::closeGrid() {
	if (std::exchange(_closing, true)) {
		return;
	}
	setAttribute(Qt::WA_TransparentForMouseEvents);
	_onClosing();
	if (!_progress) {
		finishClose();
	} else {
		animate(false);
	}
}

void AnimatedGrid::finishClose() {
	_animation.stop();
	hide();
	deleteLater();
}

void AnimatedGrid::finishOpen() {
	if (_animation.animating()) {
		_animation.stop();
		applyProgress(1.);
	}
}

void AnimatedGrid::applyProgress(float64 progress) {
	_progress = progress;
	_updateParent();
	_canvas->update();
	update();
}

void AnimatedGrid::animate(bool opening) {
	const auto reverse = !opening
		&& (_progress * kDuration / 1000. < kFadeIn + kStagger);
	if (!opening && !reverse) {
		_returnFrom = _progress;
	}
	if (!reverse) {
		_anchor = mapFromGlobal(_globalAnchor());
	}
	_scroll->show();
	const auto tick = [=] {
		applyProgress(_animation.value(opening ? 1. : 0.));
		if (_closing && !_animation.animating()) {
			finishClose();
		}
	};
	_animation.start(
		tick,
		_progress,
		opening ? 1. : 0.,
		reverse ? crl::time(_progress * kDuration) : kDuration,
		anim::linear);
}

void AnimatedGrid::resizeEvent(QResizeEvent *e) {
	RpWidget::resizeEvent(e);
	if (const auto child = childGrid()) {
		child->setGeometry(rect());
	}
	_scroll->setGeometry(rect());
	layoutCells();
}

void AnimatedGrid::layoutCells() {
	const auto rows = (itemCount() + columns() - 1) / columns();
	_canvas->resize(width(), std::max(height(), _top + rows * rowHeight()));
	_canvas->update();
	update();
}

QRect AnimatedGrid::cellRect(int index) const {
	const auto column = index % columns();
	const auto left = column * width() / columns();
	const auto row = index / columns();
	return style::rtlrect(
		left,
		_top + row * rowHeight(),
		(column + 1) * width() / columns() - left,
		rowHeight(),
		width());
}

std::pair<int, int> AnimatedGrid::cellsInside(QRect clip) const {
	const auto h = rowHeight();
	const auto top = (clip.top() - _top) / h;
	const auto first = std::max(0, top) * columns();
	const auto last = (clip.bottom() / h + 2) * columns();
	return { first, std::min(itemCount(), last) };
}

int AnimatedGrid::indexAt(QPoint point) const {
	if (const auto child = childGrid()) {
		const auto clip = rect().translated(0, _scroll->scrollTop());
		if (!clip.contains(point)) {
			return -1;
		}
		const auto [first, end] = cellsInside(clip);
		for (auto i = end; i-- > first;) {
			const auto cell = cellRect(i);
			if (cell.contains(child->parentCellPoint(_canvas, cell, point))) {
				return i;
			}
		}
		return -1;
	}
	if (!width()
		|| point.y() < _top
		|| point.x() < 0
		|| point.x() >= width()) {
		return -1;
	}
	const auto x = style::RightToLeft()
		? width() - 1 - point.x()
		: point.x();
	const auto column = ((x + 1) * columns() - 1) / width();
	const auto index = (point.y() - _top)
		/ rowHeight()
		* columns()
		+ column;
	return (index < itemCount()) ? index : -1;
}

bool AnimatedGrid::eventFilter(QObject *object, QEvent *event) {
	if (object == _canvas
		&& (event->type() == QEvent::MouseMove
			|| event->type() == QEvent::MouseButtonPress
			|| event->type() == QEvent::MouseButtonRelease)) {
		const auto mouse = static_cast<QMouseEvent*>(event);
		_active = indexAt(mouse->position().toPoint());
		_canvas->setCursor(_active >= 0
			? Qt::PointingHandCursor
			: Qt::ArrowCursor);
		_canvas->update();
		if (mouse->button() == Qt::LeftButton) {
			const auto id = _active >= 0
				? std::optional(itemKey(_active))
				: std::nullopt;
			if (event->type() == QEvent::MouseButtonPress) {
				_pressed = id;
			} else if (id && base::take(_pressed) == id) {
				choose();
			}
			return true;
		}
	}
	return RpWidget::eventFilter(object, event);
}

bool AnimatedGrid::navigate(int key) {
	const auto horizontal = style::RightToLeft() ? -1 : 1;
	const auto step = (key == Qt::Key_Left) ? -horizontal
		: (key == Qt::Key_Right) ? horizontal
		: (key == Qt::Key_Down) ? columns()
		: (key == Qt::Key_Up) ? -columns() : 0;
	if (!step || !itemCount()) {
		return false;
	}
	_active
		= std::clamp(_active < 0 ? 0 : _active + step, 0, itemCount() - 1);
	const auto cell = cellRect(_active);
	_scroll->scrollToY(cell.top(), cell.bottom() + 1);
	_canvas->update();
	return true;
}

void AnimatedGrid::updateSelection() {
	_canvas->update();
	update();
}

void AnimatedGrid::paintCells(QPainter &p, QRect clip) {
	if (!itemCount()) {
		paintEmpty(p, clip);
		return;
	}
	const auto [first, end] = cellsInside(clip);
	const auto pivot = _anchor + QPoint(0, _scroll->scrollTop());
	for (auto i = first; i < end; ++i) {
		const auto cell = cellRect(i);
		p.save();
		if (const auto child = childGrid()) {
			child->transformParentCell(p, _canvas, cell);
		}
		if (_list) {
			p.translate(width() * (1. - _progress), 0);
		} else if (_progress < 1.) {
			ApplyMotion(p, CellMotion(
				cell,
				pivot,
				clip,
				motionProgress(),
				!_returnFrom,
				!_returnFrom));
		}
		paintCell(p, i, cell);
		p.restore();
	}
}

} // namespace Ui
