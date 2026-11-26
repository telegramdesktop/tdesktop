/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include <QtGui/QPainterPath>

namespace Tgw {

class Dasher final {
public:
	Dasher(
		std::vector<float64> pattern,
		float64 offset,
		float64 scale,
		const QRectF &visible,
		int64 &budget,
		bool dots);

	[[nodiscard]] bool add(const QPolygonF &polygon);
	[[nodiscard]] const QPainterPath &result() const;

private:
	[[nodiscard]] bool skip(float64 distance);
	[[nodiscard]] bool walk(QPointF from, QPointF to, float64 length);
	[[nodiscard]] bool next();
	void line(QPointF from, QPointF to);

	const std::vector<float64> _pattern;
	const float64 _period = 0.;
	const float64 _offset = 0.;
	const float64 _scale = 1.;
	const QRectF _visible;
	int64 &_budget;
	const bool _dots = false;
	QPainterPath _result;
	size_t _index = 0;
	float64 _left = 0.;
	bool _drawing = false;

};

} // namespace Tgw
