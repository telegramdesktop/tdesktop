/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/media/history_view_video_message_outline.h"

namespace HistoryView {
namespace {

constexpr auto kSamples = 360;
constexpr auto kTopSample = 90;
constexpr auto kShapes = int(std::tuple_size_v<VideoMessageWeights>);
constexpr auto kHexagonApothem = 0.9581;
constexpr auto kHexagonCorner = 0.3515;
constexpr auto kSquircleSize = 0.930;
constexpr auto kSquirclePower = 3.48;
constexpr auto kHeart = std::array{
	0.9771,
	-0.0183,
	-0.0692,
	-0.0838,
	-0.0051,
	-0.0208,
	-0.0020,
	-0.0116,
	0.0001,
	-0.0057,
	0.0002,
	-0.0032,
	-0.0004,
};

using Shape = Data::VideoMessageShape;

struct Samples {
	std::array<QPointF, kSamples> directions;
	std::array<std::array<float64, kSamples>, kShapes> radii = {};
	std::array<float64, kSamples> limits = {};
};

[[nodiscard]] float64 HeartRadius(float64 theta) {
	auto result = 0.;
	for (auto k = 0; k != int(kHeart.size()); ++k) {
		result += kHeart[k] * std::cos(k * (theta - M_PI / 2.));
	}
	return result;
}

[[nodiscard]] float64 HexagonRadius(float64 theta) {
	const auto a = kHexagonApothem;
	const auto rc = kHexagonCorner;
	const auto half = M_PI / 6.;
	const auto d = a / std::cos(half) - rc / std::sin(2. * half);
	const auto tangent = std::atan2(
		rc * std::sin(half),
		d + rc * std::cos(half));
	auto psi = std::fmod(theta - M_PI / 2., 2. * half);
	if (psi < 0.) {
		psi += 2. * half;
	}
	if (psi > half) {
		psi -= 2. * half;
	}
	psi = std::abs(psi);
	if (psi < tangent) {
		const auto across = d * std::sin(psi);
		return d * std::cos(psi) + std::sqrt(rc * rc - across * across);
	}
	return a / std::cos(half - psi);
}

[[nodiscard]] float64 SquircleRadius(float64 theta) {
	const auto x = std::pow(std::abs(std::cos(theta)), kSquirclePower);
	const auto y = std::pow(std::abs(std::sin(theta)), kSquirclePower);
	return kSquircleSize * std::pow(x + y, -1. / kSquirclePower);
}

[[nodiscard]] float64 ShapeRadius(Shape shape, float64 theta) {
	switch (shape) {
	case Shape::Circle: return 1.;
	case Shape::Heart: return HeartRadius(theta);
	case Shape::Hexagon: return HexagonRadius(theta);
	case Shape::Squircle: return SquircleRadius(theta);
	}
	Unexpected("Shape in ShapeRadius.");
}

[[nodiscard]] Samples ComputeSamples() {
	auto result = Samples();
	for (auto i = 0; i != kSamples; ++i) {
		const auto theta = 2. * M_PI * i / kSamples;
		const auto x = std::cos(theta);
		const auto y = std::sin(theta);
		result.directions[i] = QPointF(x, -y);
		result.limits[i] = 1. / std::max(std::abs(x), std::abs(y));
		for (auto shape = 0; shape != kShapes; ++shape) {
			result.radii[shape][i] = ShapeRadius(Shape(shape), theta);
		}
	}
	return result;
}

[[nodiscard]] const Samples &LookupSamples() {
	static const auto result = ComputeSamples();
	return result;
}

[[nodiscard]] float64 SampleRadius(
		const Samples &samples,
		const VideoMessageWeights &weights,
		int index) {
	auto result = 0.;
	for (auto shape = 0; shape != kShapes; ++shape) {
		result += weights[shape] * samples.radii[shape][index];
	}
	return std::min(result, samples.limits[index]);
}

[[nodiscard]] float64 AngleRadius(
		const Samples &samples,
		const VideoMessageWeights &weights,
		float64 angle) {
	const auto full = float64(kSamples);
	auto position = std::fmod(angle * full / (2. * M_PI), full);
	if (position < 0.) {
		position += full;
	}
	const auto index = std::min(int(position), kSamples - 1);
	const auto fraction = position - index;
	return SampleRadius(samples, weights, index) * (1. - fraction)
		+ SampleRadius(samples, weights, (index + 1) % kSamples) * fraction;
}

[[nodiscard]] float64 HalfSide(const QRectF &box) {
	return std::min(box.width(), box.height()) / 2.;
}

} // namespace

VideoMessageWeights VideoMessageShapeWeights(Shape shape) {
	auto result = VideoMessageWeights();
	result[int(shape)] = 1.;
	return result;
}

QPainterPath VideoMessageOutline(
		const VideoMessageWeights &weights,
		const QRectF &box,
		float64 inset,
		float64 turns) {
	auto result = QPainterPath();
	if (turns == 0.) {
		return result;
	}
	const auto &samples = LookupSamples();
	const auto center = box.center();
	const auto half = HalfSide(box);
	const auto point = [&](int index) {
		const auto radius = half * SampleRadius(samples, weights, index)
			- inset;
		return center + samples.directions[index] * std::max(radius, 0.);
	};
	if (std::abs(turns) >= 1.) {
		result.moveTo(point(0));
		for (auto i = 1; i != kSamples; ++i) {
			result.lineTo(point(i));
		}
		result.closeSubpath();
		return result;
	}
	const auto sweep = turns * kSamples;
	const auto steps = int(std::abs(sweep));
	const auto step = (turns > 0.) ? 1 : (kSamples - 1);
	auto index = kTopSample;
	result.moveTo(point(index));
	for (auto i = 0; i != steps; ++i) {
		index = (index + step) % kSamples;
		result.lineTo(point(index));
	}
	if (std::abs(sweep) > steps) {
		const auto angle = (kTopSample + sweep) * 2. * M_PI / kSamples;
		result.lineTo(VideoMessageOutlinePoint(weights, box, inset, angle));
	}
	return result;
}

float64 VideoMessageOutlineRadius(
		const VideoMessageWeights &weights,
		const QRectF &box,
		float64 angle) {
	return HalfSide(box) * AngleRadius(LookupSamples(), weights, angle);
}

QPointF VideoMessageOutlinePoint(
		const VideoMessageWeights &weights,
		const QRectF &box,
		float64 inset,
		float64 angle) {
	const auto radius = VideoMessageOutlineRadius(weights, box, angle)
		- inset;
	const auto direction = QPointF(std::cos(angle), -std::sin(angle));
	return box.center() + direction * std::max(radius, 0.);
}

} // namespace HistoryView
