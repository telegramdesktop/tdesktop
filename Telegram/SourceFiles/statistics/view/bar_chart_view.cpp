/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "statistics/view/bar_chart_view.h"

#include "data/data_statistics_chart.h"
#include "statistics/view/stack_chart_common.h"
#include "statistics/chart_lines_filter_controller.h"
#include "ui/effects/animation_value_f.h"
#include "ui/painter.h"
#include "ui/rect.h"

#include "styles/style_basic.h"
#include "styles/style_statistics.h"

namespace Statistic {

BarChartView::BarChartView(bool isStack)
: _isStack(isStack)
, _cachedLineRatios(false) {
}

BarChartView::~BarChartView() = default;

void BarChartView::paint(QPainter &p, const PaintContext &c) {
	if (!c.footer) {
		const auto limits = c.xPercentageLimits;
		const auto offset = (limits.min == limits.max) ? 0. : 2.;
		_lastPaintedXIndices = {
			std::max(0., c.xIndices.min - offset),
			std::min(
				float64(c.chartData.xPercentage.size() - 1),
				c.xIndices.max + offset),
		};
	}
	BarChartView::paintChartAndSelected(p, c);
}

void BarChartView::paintChartAndSelected(
		QPainter &p,
		const PaintContext &c) {
	const auto &[localStart, localEnd] = c.footer
		? c.xIndices
		: _lastPaintedXIndices;
	const auto &[leftStart, w] = ComputeLeftStartAndStep(
		c.chartData,
		c.xPercentageLimits,
		c.rect,
		localStart);

	p.setClipRect(0, 0, c.rect.width() * 2, rect::bottom(c.rect));

	const auto opacity = p.opacity();
	auto hq = PainterHighQualityEnabler(p);

	auto bottoms = std::vector<float64>(
		localEnd - localStart + 1,
		-c.rect.y());
	auto selectedBottoms = std::vector<float64>();
	const auto hasSelectedXIndex = _isStack
		&& !c.footer
		&& (_lastSelectedXIndex >= 0);
	if (hasSelectedXIndex) {
		selectedBottoms = std::vector<float64>(c.chartData.lines.size(), 0);
		constexpr auto kSelectedAlpha = 0.5;
		p.setOpacity(
			anim::interpolateF(1.0, kSelectedAlpha, _lastSelectedXProgress));
	}

	for (auto i = 0; i < c.chartData.lines.size(); i++) {
		const auto &line = c.chartData.lines[i];
		auto path = QPainterPath();
		for (auto x = localStart; x <= localEnd; x++) {
			if (line.y[x] <= 0 && _isStack) {
				continue;
			}
			const auto yPercentage = (line.y[x] - c.heightLimits.min)
				/ float64(c.heightLimits.max - c.heightLimits.min);
			const auto yPoint = yPercentage
				* c.rect.height()
				* linesFilterController()->alpha(line.id);

			const auto bottomIndex = x - localStart;
			const auto column = QRectF(
				leftStart + (x - localStart) * w,
				c.rect.height() - bottoms[bottomIndex] - yPoint,
				w,
				yPoint);
			if (hasSelectedXIndex && (x == _lastSelectedXIndex)) {
				selectedBottoms[i] = column.y();
			}
			if (_isStack) {
				path.addRect(column);
				bottoms[bottomIndex] += yPoint;
			} else {
				if (path.isEmpty()) {
					path.moveTo(column.topLeft());
				} else {
					path.lineTo(column.topLeft());
				}
				if (x == localEnd) {
					path.lineTo(c.rect.width(), column.y());
				} else {
					path.lineTo(rect::right(column), column.y());
				}
			}
		}
		if (_isStack) {
			p.fillPath(path, line.color);
		} else {
			p.strokePath(path, line.color);
		}
	}

	for (auto i = 0; i < selectedBottoms.size(); i++) {
		p.setOpacity(opacity);
		if (selectedBottoms[i] <= 0) {
			continue;
		}
		const auto &line = c.chartData.lines[i];
		const auto yPercentage = 0.
			+ (line.y[_lastSelectedXIndex] - c.heightLimits.min)
				/ float64(c.heightLimits.max - c.heightLimits.min);
		const auto yPoint = yPercentage
			* c.rect.height()
			* linesFilterController()->alpha(line.id);

		const auto column = QRectF(
			leftStart + (_lastSelectedXIndex - localStart) * w,
			selectedBottoms[i],
			w,
			yPoint);
		p.fillRect(column, line.color);
	}

	p.setClipping(false);
}

void BarChartView::paintSelectedXIndex(
		QPainter &p,
		const PaintContext &c,
		int selectedXIndex,
		float64 progress) {
	const auto was = _lastSelectedXIndex;
	_lastSelectedXIndex = selectedXIndex;
	_lastSelectedXProgress = progress;

	if ((_lastSelectedXIndex < 0) && (was < 0)) {
		return;
	}

	if (_isStack) {
		BarChartView::paintChartAndSelected(p, c);
	} else if (selectedXIndex >= 0) {
		const auto linesFilter = linesFilterController();
		auto hq = PainterHighQualityEnabler(p);
		auto o = ScopedPainterOpacity(p, progress);
		p.setBrush(st::boxBg);
		const auto r = st::statisticsDetailsDotRadius;
		const auto isSameToken = _selectedPoints.isSame(selectedXIndex, c);
		auto linePainted = false;

		const auto &[localStart, localEnd] = _lastPaintedXIndices;
		const auto &[leftStart, w] = ComputeLeftStartAndStep(
			c.chartData,
			c.xPercentageLimits,
			c.rect,
			localStart);

		for (auto i = 0; i < c.chartData.lines.size(); i++) {
			const auto &line = c.chartData.lines[i];
			const auto lineAlpha = linesFilter->alpha(line.id);
			const auto useCache = isSameToken
				|| (lineAlpha < 1.
					&& _selectedPoints.lastRect == c.rect
					&& !linesFilter->isEnabled(line.id));
			if (!useCache) {
				// Calculate.
				const auto x = _lastSelectedXIndex;
				const auto yPercentage = (line.y[x] - c.heightLimits.min)
					/ float64(c.heightLimits.max - c.heightLimits.min);
				const auto yPoint = (1. - yPercentage) * c.rect.height();

				const auto xPoint = leftStart + (x - localStart + 0.5) * w;
				_selectedPoints.points[line.id] = QPointF(
					xPoint,
					c.rect.y() + yPoint);
			}

			if (!linePainted && lineAlpha) {
				[[maybe_unused]] const auto o = ScopedPainterOpacity(
					p,
					p.opacity() * progress * kRulerLineAlpha);
				const auto lineRect = QRectF(
					_selectedPoints.points[line.id].x()
						- (st::lineWidth / 2.),
					c.rect.y(),
					st::lineWidth,
					c.rect.height());
				p.fillRect(lineRect, st::boxTextFg);
				linePainted = true;
			}

			// Paint.
			auto o = ScopedPainterOpacity(p, lineAlpha * p.opacity());
			p.setPen(QPen(line.color, st::statisticsChartLineWidth));
			p.drawEllipse(_selectedPoints.points[line.id], r, r);
		}
		_selectedPoints.lastXIndex = selectedXIndex;
		_selectedPoints.lastRect = c.rect;
		_selectedPoints.lastHeightLimits = c.heightLimits;
		_selectedPoints.lastXLimits = c.xPercentageLimits;
	}
}

int BarChartView::findXIndexByPosition(
		const Data::StatisticalChart &chartData,
		const Limits &xPercentageLimits,
		const QRect &rect,
		float64 xPos) {
	if ((xPos < rect.x()) || (xPos > (rect.x() + rect.width()))) {
		return _lastSelectedXIndex = -1;
	}
	const auto &[localStart, localEnd] = _lastPaintedXIndices;
	const auto &[leftStart, w] = ComputeLeftStartAndStep(
		chartData,
		xPercentageLimits,
		rect,
		localStart);

	if (w <= 0.) {
		return _lastSelectedXIndex = -1;
	}
	auto offset = std::floor((xPos - leftStart) / w);
	if (xPos < leftStart + offset * w) {
		--offset;
	} else if (xPos >= leftStart + (offset + 1.) * w) {
		++offset;
	}
	const auto index = localStart + offset;
	return _lastSelectedXIndex = (index >= localStart && index <= localEnd)
		? int(index)
		: -1;
}

AbstractChartView::HeightLimits BarChartView::heightLimits(
		Data::StatisticalChart &chartData,
		Limits xIndices) {
	if (!_isStack) {
		if (!_cachedLineRatios) {
			_cachedLineRatios.init(chartData);
		}

		return DefaultHeightLimits(
			_cachedLineRatios,
			linesFilterController(),
			chartData,
			xIndices);
	}
	const auto filter = linesFilterController();
	auto enabled = std::vector<int>();
	enabled.reserve(chartData.lines.size());
	for (auto i = 0; i != chartData.lines.size(); ++i) {
		if (filter->isEnabled(chartData.lines[i].id)) {
			enabled.push_back(i);
		}
	}
	if (!_cachedHeightLimits.ySumSegmentTree
		|| _cachedHeightLimits.enabled != enabled) {
		auto sums = std::vector<ChartValue>(chartData.x.size());
		for (const auto index : enabled) {
			const auto &values = chartData.lines[index].y;
			for (auto i = 0; i != sums.size(); ++i) {
				sums[i] += values[i];
			}
		}
		const auto maxValueFull = std::max(ranges::max(sums), ChartValue(1));
		_cachedHeightLimits.enabled = std::move(enabled);
		_cachedHeightLimits.ySumSegmentTree = SegmentTree(std::move(sums));
		_cachedHeightLimits.full = { 0., float64(maxValueFull) };
	}
	const auto max = std::max(
		_cachedHeightLimits.ySumSegmentTree.rMaxQ(
			xIndices.min,
			xIndices.max),
		ChartValue(1));
	return {
		.full = _cachedHeightLimits.full,
		.ranged = { 0., float64(max) },
	};
}

} // namespace Statistic
