/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "tgw/tgw_painter_brushes.h"

#include "tgw/tgw_painter.h"

namespace Tgw {
namespace {

constexpr auto kStopEpsilon = 1e-4;
constexpr auto kMiterLimit = 4.;

[[nodiscard]] QGradientStops OrderedStops(
		const std::vector<twlite::Stop> &stops,
		bool reversed) {
	auto result = QGradientStops();
	result.reserve(int(stops.size()));
	auto previous = 0.;
	for (const auto &stop : stops) {
		if (std::isfinite(stop.offset)) {
			previous = std::clamp(float64(stop.offset), previous, 1.);
			result.push_back(QGradientStop(previous, ToColor(stop.color)));
		}
	}
	if (reversed) {
		std::reverse(result.begin(), result.end());
		for (auto &stop : result) {
			stop.first = 1. - stop.first;
		}
	}
	return result;
}

[[nodiscard]] QGradientStops RunEnds(const QGradientStops &stops) {
	auto result = QGradientStops();
	const auto count = stops.size();
	for (auto i = 0; i != count; ++i) {
		const auto offset = stops[i].first;
		if (i == 0
			|| i + 1 == count
			|| stops[i - 1].first != offset
			|| stops[i + 1].first != offset) {
			result.push_back(stops[i]);
		}
	}
	return result;
}

[[nodiscard]] QGradientStops SeparatedPairs(QGradientStops stops) {
	const auto count = stops.size();
	for (auto i = 0; i + 1 < count; ++i) {
		const auto offset = stops[i].first;
		if (stops[i + 1].first != offset) {
			continue;
		}
		const auto below = (i > 0) ? stops[i - 1].first : 0.;
		const auto above = (i + 2 < count) ? stops[i + 2].first : 1.;
		stops[i].first = offset
			- std::min(kStopEpsilon / 2., (offset - below) / 3.);
		stops[i + 1].first = offset
			+ std::min(kStopEpsilon / 2., (above - offset) / 3.);
		++i;
	}
	return stops;
}

[[nodiscard]] QGradientStops StrictStops(
		const std::vector<twlite::Stop> &stops,
		bool reversed) {
	return SeparatedPairs(RunEnds(OrderedStops(stops, reversed)));
}

[[nodiscard]] bool Uniform(const QGradientStops &stops) {
	const auto &color = stops.front().second;
	return ranges::all_of(stops, [&](const QGradientStop &stop) {
		return (stop.second == color);
	});
}

[[nodiscard]] QBrush StopsBrush(
		QGradient &gradient,
		const QGradientStops &stops) {
	if (stops.isEmpty()) {
		return QBrush();
	} else if (Uniform(stops)) {
		return QBrush(stops.back().second);
	}
	gradient.setStops(stops);
	return QBrush(gradient);
}

[[nodiscard]] QBrush RadialBrush(
		QPointF centre,
		float64 radiusX,
		float64 radiusY,
		QPointF focal,
		const std::vector<twlite::Stop> &stops) {
	if (!Finite(centre)
		|| !Finite(focal)
		|| !std::isfinite(radiusX)
		|| !std::isfinite(radiusY)) {
		return QBrush();
	}
	const auto strict = StrictStops(stops, false);
	if (!(radiusX > 0.) || !(radiusY > 0.)) {
		return strict.isEmpty() ? QBrush() : QBrush(strict.back().second);
	}
	const auto offset = focal - centre;
	auto gradient = QRadialGradient(
		QPointF(),
		1.,
		QPointF(offset.x() / radiusX, offset.y() / radiusY));
	auto result = StopsBrush(gradient, strict);
	if (result.gradient()) {
		result.setTransform(QTransform(
			radiusX,
			0.,
			0.,
			radiusY,
			centre.x(),
			centre.y()));
	}
	return result;
}

[[nodiscard]] QBrush PaintBrush(
		int kind,
		QPointF from,
		QPointF to,
		float64 radius,
		QPointF focal,
		const std::vector<twlite::Stop> &stops,
		twlite::Color color) {
	const auto gradient = stops.empty() ? 0 : kind;
	switch (gradient) {
	case 1: return LinearBrush(from, to, stops);
	case 2: return RadialBrush(from, radius, radius, focal, stops);
	}
	return SolidBrush(color);
}

[[nodiscard]] QBrush StrokeBrush(const twlite::Path &path) {
	const auto &g = path.sg;
	return PaintBrush(
		path.stroke_gradient,
		QPointF(g[0], g[1]),
		QPointF(g[2], g[3]),
		g[4],
		QPointF(g[5], g[6]),
		path.stroke_stops,
		path.stroke_color);
}

} // namespace

QColor ToColor(twlite::Color color) {
	return QColor(color.r, color.g, color.b, color.a);
}

QBrush SolidBrush(twlite::Color color) {
	return color.a ? QBrush(ToColor(color)) : QBrush();
}

QBrush BackgroundBrush(const twlite::Command &command) {
	const auto origin = QPointF(command.ax, command.ay);
	switch (command.kind) {
	case twlite::Cmd::Linear:
		return LinearBrush(
			origin,
			QPointF(command.bx, command.by),
			command.stops);
	case twlite::Cmd::Radial:
		return RadialBrush(
			origin,
			command.bx,
			command.by,
			origin,
			command.stops);
	case twlite::Cmd::Conic:
		return ConicBrush(origin, command.bx, command.stops);
	default:
		return QBrush();
	}
}

QBrush PathBrush(const twlite::Path &path) {
	return PaintBrush(
		path.gradient,
		QPointF(path.x1, path.y1),
		QPointF(path.x2, path.y2),
		path.r,
		QPointF(path.fx, path.fy),
		path.stops,
		path.fill_color);
}

int64 StrokeStops(const twlite::Path &path) {
	const auto gradient = (path.stroke_gradient == 1)
		|| (path.stroke_gradient == 2);
	return (path.stroke && gradient) ? int64(path.stroke_stops.size()) : 0;
}

float64 MiterLimit(const twlite::Path &path) {
	return std::isfinite(path.miter_limit)
		? std::max(float64(path.miter_limit), 1.)
		: kMiterLimit;
}

QPen PathPen(const twlite::Path &path) {
	auto result = QPen(
		StrokeBrush(path),
		float64(path.stroke_width),
		Qt::SolidLine,
		PathCap(path.line_cap),
		PathJoin(path.line_join));
	result.setMiterLimit(MiterLimit(path));
	return result;
}

QBrush GradientBrush(
		QGradient &gradient,
		const std::vector<twlite::Stop> &stops,
		bool reversed) {
	return StopsBrush(gradient, StrictStops(stops, reversed));
}

QBrush LinearBrush(
		QPointF from,
		QPointF to,
		const std::vector<twlite::Stop> &stops) {
	if (!Finite(from) || !Finite(to)) {
		return QBrush();
	}
	const auto strict = StrictStops(stops, false);
	if (from == to && !strict.isEmpty()) {
		return QBrush(strict.back().second);
	}
	auto gradient = QLinearGradient(from, to);
	return StopsBrush(gradient, strict);
}

QBrush ConicBrush(
		QPointF centre,
		float64 from,
		const std::vector<twlite::Stop> &stops) {
	if (!Finite(centre) || !std::isfinite(from)) {
		return QBrush();
	}
	const auto turn = std::fmod(from, 360.);
	// CSS turns clockwise from 12 o'clock, Qt counter-clockwise from 3 o'clock.
	auto gradient = QConicalGradient(
		centre,
		std::fmod(90. - turn + 360., 360.));
	return GradientBrush(gradient, stops, true);
}

Qt::PenCapStyle PathCap(int cap) {
	constexpr auto styles = std::array{
		Qt::FlatCap,
		Qt::RoundCap,
		Qt::SquareCap,
	};
	return (cap >= 0 && cap < int(styles.size()))
		? styles[cap]
		: styles.front();
}

Qt::PenJoinStyle PathJoin(int join) {
	constexpr auto styles = std::array{
		Qt::SvgMiterJoin,
		Qt::RoundJoin,
		Qt::BevelJoin,
	};
	return (join >= 0 && join < int(styles.size()))
		? styles[join]
		: styles.front();
}

} // namespace Tgw
