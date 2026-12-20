/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/media/history_view_video_message_shape.h"

#include "data/data_document.h"
#include "media/streaming/media_streaming_instance.h"
#include "media/streaming/media_streaming_player.h"
#include "ui/painter.h"

namespace HistoryView {
namespace {

constexpr auto kSamples = 360;
constexpr auto kTopSample = 90;
constexpr auto kShapes = int(std::tuple_size_v<VideoMessageWeights>);
constexpr auto kShapedScale = 1.075;
constexpr auto kSettledSeconds = 1.;
constexpr auto kSpringFrequency = 2. * M_PI / 0.46;
constexpr auto kSpringDamping = 1. - 0.36;
constexpr auto kLayoutFrequency = 2. * M_PI / 0.70;
constexpr auto kLayoutDamping = 1. - 0.24;
constexpr auto kInsetRatio = 96. / 265.;
constexpr auto kSwapBulge = 1.14;
constexpr auto kSwapPower = 2.5;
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
using Values = std::array<float64, 4>;

struct Samples {
	std::array<QPointF, kSamples> directions;
	std::array<std::array<float64, kSamples>, kShapes> radii = {};
	std::array<float64, kSamples> limits = {};
};

enum class Motion : uchar {
	Map,
	Shape,
	Layout,
};

struct Transition {
	Values from = {};
	Values to = {};
	int64 start = 0;
	bool instant = true;
	Motion motion = Motion::Map;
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

[[nodiscard]] Values OneHot(Shape shape) {
	auto result = Values();
	result[int(shape)] = 1.;
	return result;
}

[[nodiscard]] float64 SpringProgress(float64 seconds, Motion motion) {
	const auto layout = (motion == Motion::Layout);
	const auto frequency = layout ? kLayoutFrequency : kSpringFrequency;
	const auto damping = layout ? kLayoutDamping : kSpringDamping;
	const auto decay = damping * frequency;
	const auto damped = frequency * std::sqrt(1. - damping * damping);
	const auto phase = damped * seconds;
	if (seconds <= 0.) {
		return 0.;
	} else if (seconds >= kSettledSeconds
		|| (motion != Motion::Shape && phase >= std::acos(-damping))) {
		return 1.;
	}
	return 1. - std::exp(-decay * seconds)
		* (std::cos(phase) + (decay / damped) * std::sin(phase));
}

[[nodiscard]] float64 Elapsed(
		int64 from,
		int64 till,
		float64 secondsPerTick) {
	const auto ticks = uint64(till) - uint64(from);
	return !ticks
		? 0.
		: (secondsPerTick > 0.)
		? (float64(ticks) * secondsPerTick)
		: kSettledSeconds;
}

[[nodiscard]] Values Evaluate(
		const Transition &transition,
		int64 pts,
		float64 secondsPerTick) {
	if (transition.instant) {
		return transition.to;
	}
	const auto progress = SpringProgress(
		Elapsed(transition.start, pts, secondsPerTick),
		transition.motion);
	auto result = Values();
	for (auto i = 0; i != int(result.size()); ++i) {
		const auto from = transition.from[i];
		result[i] = from + (transition.to[i] - from) * progress;
	}
	return result;
}

void Retarget(
		Transition &transition,
		const Values &target,
		const Data::VideoMessageEvent &event,
		float64 secondsPerTick) {
	if (transition.motion == Motion::Layout
		&& !event.instant
		&& transition.to == target) {
		return;
	}
	transition.from = Evaluate(transition, event.pts, secondsPerTick);
	transition.to = target;
	transition.start = event.pts;
	transition.instant = event.instant;
}

[[nodiscard]] Transition Settled(const Values &values) {
	return { .from = values, .to = values };
}

[[nodiscard]] Values RectValues(const QRectF &rect) {
	return { rect.x(), rect.y(), rect.width(), rect.height() };
}

[[nodiscard]] QRectF SourceSquare(const Values &values) {
	const auto [x, y, w, h] = values;
	const auto side = std::min(w, h);
	const auto left = x + (w - side) / 2.;
	const auto top = y + (h - side) / 2.;
	return QRectF(left, top, side, side);
}

[[nodiscard]] float64 ShortSide(const QRectF &rect) {
	return std::min(rect.width(), rect.height());
}

[[nodiscard]] const Data::VideoMessageTrackMap *LookupFirstMap(
		const RoundData &round) {
	using Map = Data::VideoMessageTrackMap;
	for (const auto &event : round.events) {
		if (const auto map = std::get_if<Map>(&event.change)) {
			return map;
		}
	}
	return nullptr;
}

[[nodiscard]] float64 MainRadius(const RoundData &round) {
	return round.noncircle ? (1. / kShapedScale) : 1.;
}

[[nodiscard]] Values FlagValues(bool flag) {
	return { flag ? 1. : 0. };
}

[[nodiscard]] Values CornerValues(
		const Data::VideoMessagePipCorner &corner,
		float64 limit) {
	return { corner.left ? -limit : limit, corner.bottom ? limit : -limit };
}

[[nodiscard]] Values MoveValues(
		QPointF position,
		float64 reference,
		float64 limit) {
	return {
		std::clamp(2. * position.x() / reference - 1., -limit, limit),
		std::clamp(2. * position.y() / reference - 1., -limit, limit),
	};
}

struct State {
	QRectF source;
	QRectF secondary;
	QPointF center;
	VideoMessageWeights weights = {};
	float64 shown = 0.;
	float64 swapped = 0.;
	bool forward = true;
};

[[nodiscard]] State ComputeState(
		const RoundData &round,
		const VideoMessageFrameInfo &frame) {
	const auto timed = (frame.pts != ::Media::kTimeUnknown)
		&& (frame.secondsPerTick > 0.)
		&& std::isfinite(frame.secondsPerTick);
	const auto now = timed ? frame.pts : int64(0);
	const auto perTick = timed ? frame.secondsPerTick : 0.;
	const auto whole = QRectF(QPointF(), QSizeF(frame.size));
	const auto main = MainRadius(round);
	const auto limit = main * (1. - kInsetRatio);
	auto primary = Settled(RectValues(whole));
	auto secondary = std::optional<Transition>();
	auto outline = Transition{
		.from = OneHot(Shape::Circle),
		.to = OneHot(Shape::Circle),
		.motion = Motion::Shape,
	};
	auto swapped = Transition{ .motion = Motion::Layout };
	auto shown = Transition{ .motion = Motion::Layout };
	const auto topRight = CornerValues({}, limit);
	auto place = Transition{
		.from = topRight,
		.to = topRight,
		.motion = Motion::Layout,
	};
	auto mapped = false;
	auto reference = 0.;
	for (const auto &event : round.events) {
		if (event.pts > now) {
			break;
		}
		v::match(event.change, [&](const Data::VideoMessageTrackMap &map) {
			const auto target = RectValues(map.primary);
			const auto dual = !map.secondary.isEmpty();
			if (dual && !mapped) {
				primary = Settled(target);
			} else {
				Retarget(primary, target, event, perTick);
			}
			mapped = true;
			if (!dual) {
				secondary = std::nullopt;
			} else if (!secondary) {
				secondary = Settled(RectValues(map.secondary));
			} else {
				Retarget(*secondary, RectValues(map.secondary), event, perTick);
			}
		}, [&](Shape shape) {
			Retarget(outline, OneHot(shape), event, perTick);
		}, [&](const Data::VideoMessageLayout &layout) {
			Retarget(swapped, FlagValues(layout.swapped), event, perTick);
			Retarget(shown, FlagValues(layout.pip), event, perTick);
		}, [&](QPointF position) {
			if (!reference) {
				const auto first = LookupFirstMap(round);
				reference = ShortSide(first ? first->primary : whole);
			}
			Retarget(
				place,
				MoveValues(position, reference, limit),
				event,
				perTick);
		}, [&](const Data::VideoMessagePipCorner &corner) {
			Retarget(place, CornerValues(corner, limit), event, perTick);
		});
	}
	auto weights = Evaluate(outline, now, perTick);
	for (auto &weight : weights) {
		weight *= main;
	}
	auto result = State{
		.source = SourceSquare(Evaluate(primary, now, perTick)),
		.weights = weights,
	};
	if (secondary) {
		const auto center = Evaluate(place, now, perTick);
		const auto visibility = Evaluate(shown, now, perTick)[0];
		const auto roles = Evaluate(swapped, now, perTick)[0];
		result.secondary = SourceSquare(Evaluate(*secondary, now, perTick));
		result.center = QPointF(center[0], center[1]);
		result.shown = std::clamp(visibility, 0., 1.);
		result.swapped = std::clamp(roles, 0., 1.);
		result.forward = (swapped.to[0] >= swapped.from[0]);
	}
	return result;
}

[[nodiscard]] VideoMessagePicture SwapPicture(
		const VideoMessageWeights &weights,
		QPointF anchor,
		float64 inset,
		float64 main,
		float64 progress,
		float64 side) {
	const auto share = std::pow(1. - progress, kSwapPower);
	const auto radius = inset + (main - inset) * share;
	if (radius <= 0.) {
		return {};
	}
	const auto length = std::hypot(anchor.x(), anchor.y());
	const auto corner = main * (1. - kInsetRatio) * M_SQRT2;
	const auto normal = (length > 0.)
		? QPointF(anchor.y(), -anchor.x()) / length
		: QPointF(-1., -1.) / M_SQRT2;
	const auto bulge = side * kSwapBulge * std::max(length, corner);
	const auto control = -anchor / 2. + bulge * normal;
	const auto center = progress * progress * anchor
		+ 2. * progress * (1. - progress) * control;
	const auto limit = std::max(main - radius, 0.);
	const auto circle = OneHot(Shape::Circle);
	auto result = VideoMessagePicture{
		.center = QPointF(
			std::clamp(center.x(), -limit, limit),
			std::clamp(center.y(), -limit, limit)),
		.size = radius / main,
	};
	for (auto i = 0; i != kShapes; ++i) {
		result.weights[i] = share * weights[i]
			+ (1. - share) * main * circle[i];
	}
	return result;
}

[[nodiscard]] VideoMessageDrawn ComposeDrawn(
		const State &state,
		float64 main) {
	auto result = VideoMessageDrawn{ .outline = state.weights };
	auto &[primary, secondary] = result.pictures;
	if (state.secondary.isEmpty()) {
		primary = { .size = 1., .weights = state.weights };
		return result;
	}
	const auto full = kInsetRatio * main;
	const auto inset = full * state.shown;
	const auto anchor = state.center * (main - inset) / (main - full);
	const auto side = state.forward ? 1. : -1.;
	primary = SwapPicture(
		state.weights,
		anchor,
		inset,
		main,
		state.swapped,
		side);
	secondary = SwapPicture(
		state.weights,
		anchor,
		inset,
		main,
		1. - state.swapped,
		-side);
	return result;
}

[[nodiscard]] QRectF PictureBox(
		const VideoMessagePicture &picture,
		const QRectF &box) {
	const auto half = HalfSide(box);
	const auto center = box.center() + picture.center * half;
	const auto side = picture.size * 2. * half;
	return QRectF(
		center.x() - side / 2.,
		center.y() - side / 2.,
		side,
		side);
}

void PaintPicture(
		QPainter &p,
		const QRectF &target,
		const QRectF &source,
		const VideoMessageWeights &weights,
		const QImage &image,
		QSize frame) {
	const auto visible = source.intersected(
		QRectF(QPointF(), QSizeF(frame)));
	p.save();
	{
		auto hq = PainterHighQualityEnabler(p);
		p.setClipPath(
			VideoMessageOutline(weights, target),
			Qt::IntersectClip);
		if (visible.isEmpty() || image.isNull()) {
			p.fillRect(target, st::imageBg);
		} else {
			const auto kx = target.width() / source.width();
			const auto ky = target.height() / source.height();
			const auto drawn = QRectF(
				target.x() + (visible.x() - source.x()) * kx,
				target.y() + (visible.y() - source.y()) * ky,
				visible.width() * kx,
				visible.height() * ky);
			if (visible != source) {
				auto missing = QPainterPath();
				missing.addRect(target);
				missing.addRect(drawn);
				p.fillPath(missing, st::imageBg);
			}
			const auto sx = image.width() / float64(frame.width());
			const auto sy = image.height() / float64(frame.height());
			const auto from = QRectF(
				visible.x() * sx,
				visible.y() * sy,
				visible.width() * sx,
				visible.height() * sy);
			p.drawImage(drawn, image, from);
		}
	}
	p.restore();
}

} // namespace

const RoundData *LookupVideoMessageShapes(
		not_null<const DocumentData*> document) {
	const auto round = document->round();
	return (round && !round->events.empty()) ? round : nullptr;
}

QSize VideoMessageFrameSize(const ::Media::Streaming::Instance &instance) {
	const auto real = instance.info().video.realSize;
	return !real.isEmpty()
		? real
		: instance.ready()
		? instance.player().videoSize()
		: QSize();
}

::Media::Streaming::FrameRequest VideoMessageFrameRequest(
		const RoundData &round,
		QSize frame,
		int side) {
	const auto shorter = float64(
		std::max(std::min(frame.width(), frame.height()), 1));
	const auto longer = float64(
		std::max(std::max(frame.width(), frame.height()), 1));
	auto mapped = shorter;
	if (const auto first = LookupFirstMap(round)) {
		mapped = ShortSide(first->primary);
		if (!first->secondary.isEmpty()) {
			mapped = std::min(mapped, ShortSide(first->secondary));
		}
	}
	const auto scale = std::min(
		side / std::min(shorter, mapped),
		2. * side / longer);
	const auto size = QSize(
		std::max(int(base::SafeRound(frame.width() * scale)), 1),
		std::max(int(base::SafeRound(frame.height() * scale)), 1));
	return { .resize = size, .outer = size };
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

QPainterPath VideoMessageDrawnPath(
		const VideoMessageDrawn &drawn,
		const QRectF &box,
		float64 extend) {
	auto result = QPainterPath();
	for (const auto &picture : drawn.pictures) {
		if (picture.size > 0.) {
			result.addPath(VideoMessageOutline(
				picture.weights,
				PictureBox(picture, box),
				-extend));
		}
	}
	result.setFillRule(Qt::WindingFill);
	return result;
}

VideoMessageDrawn PaintVideoMessageFrame(
		QPainter &p,
		QRect box,
		const RoundData &round,
		const QImage &image,
		const VideoMessageFrameInfo &frame) {
	const auto state = ComputeState(round, frame);
	const auto result = ComposeDrawn(state, MainRadius(round));
	const auto &pictures = result.pictures;
	const auto sources = std::array{ state.source, state.secondary };
	const auto front = (pictures[1].size > pictures[0].size) ? 0 : 1;
	for (const auto index : { 1 - front, front }) {
		const auto &picture = pictures[index];
		if (picture.size > 0.) {
			PaintPicture(
				p,
				PictureBox(picture, box),
				sources[index],
				picture.weights,
				image,
				frame.size);
		}
	}
	return result;
}

} // namespace HistoryView
