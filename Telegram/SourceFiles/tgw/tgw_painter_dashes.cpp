/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "tgw/tgw_painter_dashes.h"

namespace Tgw {
namespace {

constexpr auto kDotStep = 1e-3;

[[nodiscard]] float64 Wrap(float64 value, float64 period) {
	const auto result = std::fmod(value, period);
	return (result < 0.) ? std::fmod(result + period, period) : result;
}

[[nodiscard]] std::optional<std::pair<float64, float64>> ClipSegment(
		QPointF from,
		QPointF to,
		const QRectF &rect) {
	const auto delta = to - from;
	const auto edges = std::array{
		std::pair{ -delta.x(), from.x() - rect.left() },
		std::pair{ delta.x(), rect.right() - from.x() },
		std::pair{ -delta.y(), from.y() - rect.top() },
		std::pair{ delta.y(), rect.bottom() - from.y() },
	};
	auto enter = 0.;
	auto leave = 1.;
	for (const auto &[direction, distance] : edges) {
		if (direction < 0.) {
			enter = std::max(enter, distance / direction);
		} else if (direction > 0.) {
			leave = std::min(leave, distance / direction);
		} else if (distance < 0.) {
			return std::nullopt;
		}
	}
	return (enter < leave)
		? std::make_optional(std::make_pair(enter, leave))
		: std::nullopt;
}

} // namespace

Dasher::Dasher(
		std::vector<float64> pattern,
		float64 offset,
		float64 scale,
		const QRectF &visible,
		int64 &budget,
		bool dots)
: _pattern(std::move(pattern))
, _period(ranges::accumulate(_pattern, 0.))
, _offset(Wrap(offset, _period))
, _scale(scale)
, _visible(visible)
, _budget(budget)
, _dots(dots) {
}

bool Dasher::add(const QPolygonF &polygon) {
	_index = 0;
	_left = _pattern.front();
	_drawing = false;
	if (!skip(_offset)) {
		return false;
	}
	for (auto i = 1; i < polygon.size(); ++i) {
		const auto from = polygon[i - 1];
		const auto delta = polygon[i] - from;
		const auto length = std::hypot(delta.x(), delta.y()) / _scale;
		if (!std::isfinite(length) || !(length > 0.)) {
			continue;
		}
		const auto chord = ClipSegment(from, polygon[i], _visible);
		if (!chord) {
			if (!skip(length)) {
				return false;
			}
			continue;
		}
		const auto [enter, leave] = *chord;
		const auto start = from + delta * enter;
		const auto end = from + delta * leave;
		const auto visible = end - start;
		if (!skip(length * enter)
			|| !walk(
				start,
				end,
				std::hypot(visible.x(), visible.y()) / _scale)
			|| !skip(length * (1. - leave))) {
			return false;
		}
	}
	return true;
}

const QPainterPath &Dasher::result() const {
	return _result;
}

bool Dasher::skip(float64 distance) {
	if (!(distance > 0.)) {
		return true;
	}
	_drawing = false;
	if (distance < _left) {
		_left -= distance;
		return true;
	}
	distance = Wrap(distance - _left, _period);
	if (!next()) {
		return false;
	}
	for (auto i = size_t(); i != _pattern.size(); ++i) {
		if (distance < _left || (distance == 0. && _left == 0.)) {
			break;
		}
		distance -= _left;
		if (!next()) {
			return false;
		}
	}
	_left = std::max(_left - distance, 0.);
	return true;
}

bool Dasher::walk(QPointF from, QPointF to, float64 length) {
	if (!(length > 0.)) {
		return true;
	}
	const auto delta = to - from;
	auto done = 0.;
	while (true) {
		const auto rest = length - done;
		const auto on = !(_index % 2);
		const auto start = from + delta * (done / length);
		if (_left > rest) {
			if (on) {
				line(start, to);
			}
			_left -= rest;
			return true;
		} else if (on) {
			// WHY: QPainterPath drops a line to the point it is at, but
			// a dash of no length is a dot under round or square caps.
			const auto step = (_dots && !(_left > 0.)) ? kDotStep : _left;
			line(start, from + delta * ((done + step) / length));
			_drawing = false;
		}
		done += _left;
		if (!next()) {
			return false;
		} else if (done >= length) {
			return true;
		}
	}
}

bool Dasher::next() {
	if (--_budget < 0) {
		return false;
	}
	_index = (_index + 1) % _pattern.size();
	_left = _pattern[_index];
	return true;
}

void Dasher::line(QPointF from, QPointF to) {
	if (!_drawing) {
		_result.moveTo(from);
		_drawing = true;
	}
	_result.lineTo(to);
}

} // namespace Tgw
