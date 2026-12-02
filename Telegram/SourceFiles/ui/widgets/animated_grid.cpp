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
namespace {

constexpr auto kDuration = crl::time(340);

float64 TopicSpring(float64 delta, float64 time) {
	const auto t = std::sqrt(800.) * (kDuration / 1000.) * time;
	return delta * (1. - (1. + t) * std::exp(-t));
}

float64 CellTravel(float64 progress) {
	static const auto curve = [] {
		auto result = QEasingCurve(QEasingCurve::BezierSpline);
		result.addCubicBezierSegment({ 0., 0. }, { .58, 1. }, { 1., 1. });
		return result;
	}();
	return curve.valueForProgress(progress);
}

} // namespace

AnimatedGrid::AnimatedGrid(
	QWidget *parent,
	int top,
	Fn<void()> finished)
: RpWidget(parent)
, _scroll(CreateChild<ScrollArea>(this, st::boxScroll))
, _canvas(_scroll->setOwnedWidget(object_ptr<RpWidget>(this)))
, _top(top)
, _finished(std::move(finished)) {
	_canvas->setMouseTracking(true);
	_canvas->installEventFilter(this);
	_canvas->paintOn([=](QPainter &p) {
		const auto clip = rect().translated(0, _scroll->scrollTop());
		paintCells(p, clip, 1.);
	});
	paintOn([=](QPainter &p) {
		p.save();
		p.setOpacity(_progress);
		p.fillRect(rect(), st::boxBg);
		p.restore();
		if (!_scroll->isHidden()) {
			return;
		}
		p.translate(0, -_scroll->scrollTop());
		const auto clip = rect().translated(0, _scroll->scrollTop());
		paintCells(p, clip, _progress);
	});
}

void AnimatedGrid::transformParentCell(
		QPainter &p,
		not_null<QWidget*> grid,
		QRect cell) const {
	const auto pivot = grid->mapFromGlobal(mapToGlobal(_anchor));
	const auto offset = rect::center(cell) - pivot;
	const auto scale = 1. + 0.25 * _progress;
	p.translate(pivot);
	p.scale(scale, scale);
	p.translate(-pivot);
	p.translate(QPointF(offset) * (0.5 * _travel));
	p.setOpacity(cell.contains(pivot)
		? 1. - _progress
		: std::max(0., 1. - 2. * _progress));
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
	if (!std::exchange(_closing, true)) {
		if (!_progress && !_animation.animating()) {
			hide();
			_finished();
		} else {
			animate(false);
		}
	}
}

void AnimatedGrid::animate(bool opening) {
	const auto from = _progress;
	_anchor = mapFromGlobal(_globalAnchor());
	_scroll->hide();
	const auto tick = [=] {
		_progress = _animation.value(opening ? 1. : 0.);
		_travel = CellTravel(_progress);
		_updateParent();
		update();
		if (!_animation.animating()) {
			if (_closing) {
				hide();
				_finished();
			} else {
				_scroll->show();
			}
		}
	};
	_animation.start(tick, from, opening ? 1. : 0., kDuration, TopicSpring);
}

void AnimatedGrid::resizeEvent(QResizeEvent *e) {
	RpWidget::resizeEvent(e);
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

int AnimatedGrid::indexAt(QPoint point) const {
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
			? style::cur_pointer
			: style::cur_default);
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

void AnimatedGrid::paintCells(QPainter &p, QRect clip, float64 progress) {
	if (!itemCount()) {
		paintEmpty(p, clip);
		return;
	}
	const auto h = rowHeight();
	const auto top = (clip.top() - _top) / h;
	const auto first = std::max(0, top) * columns();
	const auto last = (clip.bottom() / h + 2) * columns();
	const auto end = std::min(itemCount(), last);
	const auto pivot = _anchor + QPoint(0, _scroll->scrollTop());
	const auto remaining = 1. - progress;
	for (auto i = first; i < end; ++i) {
		const auto cell = cellRect(i);
		p.save();
		p.setOpacity(progress);
		p.translate(pivot);
		const auto scale = 1. - 0.25 * remaining;
		p.scale(scale, scale);
		const auto offset = rect::center(cell) - pivot;
		const auto distance = 1. - _travel;
		const auto spread = 1. - distance * distance;
		p.translate(offset * spread - rect::center(cell));
		paintCell(p, i, cell);
		p.restore();
	}
}

} // namespace Ui
