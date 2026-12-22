/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/media/history_view_video_message_line.h"

#include "history/view/media/history_view_video_message_shape.h"

namespace HistoryView {
namespace {

constexpr auto kArcStep = M_PI / 60.;

struct PictureArea {
	VideoMessageWeights weights = {};
	QRectF box;
};

[[nodiscard]] float64 Length(QPointF vector) {
	return std::hypot(vector.x(), vector.y());
}

[[nodiscard]] float64 Cross(QPointF a, QPointF b) {
	return a.x() * b.y() - a.y() * b.x();
}

[[nodiscard]] float64 DistanceOutside(
		const PictureArea &area,
		QPointF point) {
	const auto delta = point - area.box.center();
	const auto angle = std::atan2(-delta.y(), delta.x());
	return Length(delta)
		- VideoMessageOutlineRadius(area.weights, area.box, angle);
}

[[nodiscard]] std::vector<QPointF> AddVisibleEdge(
		QPainterPath &path,
		const PictureArea &area,
		const PictureArea &other,
		QPointF center,
		float64 inset) {
	auto crossings = std::vector<QPointF>();
	auto drawing = false;
	const auto add = [&](QPointF point) {
		const auto delta = point - center;
		const auto radius = Length(delta);
		if (radius <= inset) {
			drawing = false;
			return;
		}
		const auto moved = center + delta * ((radius - inset) / radius);
		if (drawing) {
			path.lineTo(moved);
		} else {
			path.moveTo(moved);
		}
		drawing = true;
	};
	const auto edge = VideoMessageOutline(area.weights, area.box);
	auto previous = QPointF();
	auto was = 0.;
	for (auto i = 0; i != edge.elementCount(); ++i) {
		const auto point = QPointF(edge.elementAt(i));
		const auto now = DistanceOutside(other, point);
		if (i > 0 && (was >= 0.) != (now >= 0.)) {
			crossings.push_back(
				previous + (point - previous) * (was / (was - now)));
			add(crossings.back());
		}
		if (now >= 0.) {
			add(point);
		} else {
			drawing = false;
		}
		previous = point;
		was = now;
	}
	return crossings;
}

[[nodiscard]] QPointF InnerCenter(
		QPointF outer,
		QPointF inner,
		const std::vector<QPointF> &crossings) {
	if (crossings.size() != 2) {
		return inner;
	}
	const auto delta = inner - outer;
	const auto first = crossings[0] - outer;
	const auto second = crossings[1] - outer;
	const auto fromFirst = Cross(first, delta);
	const auto tillSecond = Cross(delta, second);
	const auto side = Cross(first, second);
	if (fromFirst * side >= 0. && tillSecond * side >= 0.) {
		return inner;
	}
	const auto along = [&](QPointF crossing) {
		return QPointF::dotProduct(delta, crossing) / Length(crossing);
	};
	const auto &closest = (along(first) > along(second)) ? first : second;
	return outer + closest * (along(closest) / Length(closest));
}

void AddArc(
		QPainterPath &path,
		QPointF center,
		QPointF from,
		QPointF till,
		float64 radius) {
	const auto angleTo = [&](QPointF point) {
		return std::atan2(point.y() - center.y(), point.x() - center.x());
	};
	const auto start = angleTo(from);
	const auto sweep = std::remainder(angleTo(till) - start, 2. * M_PI);
	const auto steps = std::max(
		int(std::ceil(std::abs(sweep) / kArcStep)),
		1);
	for (auto i = 0; i <= steps; ++i) {
		const auto angle = start + sweep * i / steps;
		const auto point = center
			+ QPointF(std::cos(angle), std::sin(angle)) * radius;
		if (i > 0) {
			path.lineTo(point);
		} else {
			path.moveTo(point);
		}
	}
}

[[nodiscard]] bool AddNeckCorners(
		QPainterPath &path,
		const std::array<QPointF, 2> &centers,
		QPointF first,
		QPointF second,
		float64 inset) {
	const auto chord = second - first;
	const auto length = Length(chord);
	if (length <= 0.) {
		return false;
	}
	const auto normal = QPointF(-chord.y(), chord.x()) / length;
	const auto above = [&](QPointF center) {
		return QPointF::dotProduct(center - first, normal) > 0.;
	};
	const auto fits = [&](QPointF center) {
		return std::min(Length(first - center), Length(second - center))
			> inset;
	};
	const auto &[a, b] = centers;
	if (above(a) == above(b) && fits(a) && fits(b)) {
		return false;
	}
	const auto depth = std::sqrt(
		std::max(inset * inset - length * length / 4., 0.));
	for (const auto &center : centers) {
		if (fits(center)) {
			const auto target = (first + second) / 2.
				+ normal * (above(center) ? depth : -depth);
			AddArc(path, first, center, target, inset);
			AddArc(path, second, center, target, inset);
		}
	}
	return true;
}

[[nodiscard]] QPointF TurnDirection(float64 turn) {
	const auto angle = turn * 2. * M_PI;
	return { std::sin(angle), -std::cos(angle) };
}

[[nodiscard]] float64 PointTurn(QPointF delta) {
	const auto turn = std::atan2(delta.x(), -delta.y()) / (2. * M_PI);
	return (turn < 0.) ? (turn + 1.) : turn;
}

[[nodiscard]] std::optional<float64> RayCut(
		QPointF from,
		QPointF till,
		QPointF ray) {
	const auto was = ray.x() * from.y() - ray.y() * from.x();
	const auto now = ray.x() * till.y() - ray.y() * till.x();
	if ((was < 0.) == (now < 0.)) {
		return std::nullopt;
	}
	const auto result = was / (was - now);
	const auto point = from + (till - from) * result;
	return (QPointF::dotProduct(point, ray) >= 0.)
		? result
		: std::optional<float64>();
}

[[nodiscard]] std::optional<QPointF> ClosestPoint(
		const QPainterPath &line,
		QPointF center,
		float64 progress) {
	auto result = std::optional<QPointF>();
	auto closest = 1.;
	for (auto i = 1; i < line.elementCount(); ++i) {
		if (line.elementAt(i).isMoveTo()) {
			continue;
		}
		for (const auto index : { i - 1, i }) {
			const auto point = QPointF(line.elementAt(index));
			const auto distance = std::abs(
				std::remainder(PointTurn(point - center) - progress, 1.));
			if (closest > distance) {
				closest = distance;
				result = point;
			}
		}
	}
	return result;
}

} // namespace

QPainterPath VideoMessageJointLine(
		const VideoMessageDrawn &drawn,
		const QRectF &box,
		float64 inset) {
	const auto area = [&](const VideoMessagePicture &picture) {
		return PictureArea{
			picture.weights,
			VideoMessagePictureBox(picture, box),
		};
	};
	const auto &[first, second] = drawn.pictures;
	const auto outer = area((first.size < second.size) ? second : first);
	const auto inner = area((first.size < second.size) ? first : second);
	auto result = QPainterPath();
	const auto center = outer.box.center();
	const auto found = AddVisibleEdge(result, outer, inner, center, inset);
	const auto centers = std::array{
		center,
		InnerCenter(center, inner.box.center(), found),
	};
	const auto other = AddVisibleEdge(
		result,
		inner,
		outer,
		centers[1],
		inset);
	const auto &crossings = found.empty() ? other : found;
	if (crossings.size() == 2
		&& AddNeckCorners(
			result,
			centers,
			crossings[0],
			crossings[1],
			inset)) {
		return result;
	}
	for (const auto &crossing : crossings) {
		AddArc(result, crossing, centers[0], centers[1], inset);
	}
	return result;
}

VideoMessageJointCut VideoMessageJointProgress(
		const QPainterPath &line,
		QPointF center,
		float64 progress,
		bool reversed) {
	auto result = VideoMessageJointCut();
	auto &path = result.path;
	const auto empty = (progress == (reversed ? 1. : 0.));
	const auto top = TurnDirection(0.);
	const auto ray = TurnDirection(progress);
	auto farthest = -1.;
	for (auto i = 1; i < line.elementCount(); ++i) {
		if (line.elementAt(i).isMoveTo()) {
			continue;
		}
		const auto from = QPointF(line.elementAt(i - 1)) - center;
		const auto till = QPointF(line.elementAt(i)) - center;
		const auto at = [&](float64 share) {
			return from + (till - from) * share;
		};
		const auto start = RayCut(from, till, top).value_or(0.);
		const auto hit = RayCut(from, till, ray);
		if (hit && Length(at(*hit)) > farthest) {
			farthest = Length(at(*hit));
			result.end = center + at(*hit);
		}
		const auto cut = hit.value_or(0.);
		const auto stops = std::array{
			0.,
			std::min(start, cut),
			std::max(start, cut),
			1.,
		};
		for (auto j = 1; j != int(stops.size()); ++j) {
			const auto middle = at((stops[j - 1] + stops[j]) / 2.);
			if (empty
				|| stops[j - 1] >= stops[j]
				|| (PointTurn(middle) < progress) == reversed) {
				continue;
			}
			const auto begin = center + at(stops[j - 1]);
			if (path.isEmpty() || path.currentPosition() != begin) {
				path.moveTo(begin);
			}
			path.lineTo(center + at(stops[j]));
		}
	}
	if (!result.end) {
		result.end = ClosestPoint(line, center, progress);
	}
	return result;
}

float64 VideoMessageJointDragged(
		const QPainterPath &line,
		QPointF center,
		QPointF offset,
		float64 progress,
		float64 reach) {
	auto closest = reach;
	auto nearest = offset;
	for (auto i = 1; i < line.elementCount(); ++i) {
		if (line.elementAt(i).isMoveTo()) {
			continue;
		}
		const auto from = QPointF(line.elementAt(i - 1)) - center;
		const auto delta = QPointF(line.elementAt(i)) - center - from;
		const auto square = QPointF::dotProduct(delta, delta);
		const auto share = (square > 0.)
			? (QPointF::dotProduct(offset - from, delta) / square)
			: 0.;
		const auto point = from + delta * std::clamp(share, 0., 1.);
		const auto distance = Length(point - offset);
		if (closest > distance) {
			closest = distance;
			nearest = point;
		}
	}
	const auto length = Length(offset);
	if (closest >= reach || length <= 0.) {
		return progress;
	}
	const auto limit = (reach - closest) / (2. * M_PI * length);
	const auto shift = std::remainder(PointTurn(nearest) - progress, 1.);
	return std::clamp(progress + std::clamp(shift, -limit, limit), 0., 1.);
}

} // namespace HistoryView
