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

constexpr auto kShapes = int(std::tuple_size_v<VideoMessageWeights>);
constexpr auto kSettledSeconds = 1.;
constexpr auto kSpringFrequency = 2. * M_PI / 0.46;
constexpr auto kSpringDamping = 1. - 0.36;
constexpr auto kLayoutFrequency = 2. * M_PI / 0.70;
constexpr auto kLayoutDamping = 1. - 0.24;
constexpr auto kCoveredLimit = 0.001;
constexpr auto kInsetRatio = 96. / 265.;
constexpr auto kSwapBulge = 1.14;
constexpr auto kSwapPower = 2.5;

using Shape = Data::VideoMessageShape;
using Values = std::array<float64, 4>;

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
	return round.noncircle ? (1. / kVideoMessageShapedScale) : 1.;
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
		.from = VideoMessageShapeWeights(Shape::Circle),
		.to = VideoMessageShapeWeights(Shape::Circle),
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
			Retarget(outline, VideoMessageShapeWeights(shape), event, perTick);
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
	const auto circle = VideoMessageShapeWeights(Shape::Circle);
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
	auto result = VideoMessageDrawn();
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

[[nodiscard]] bool Covers(
		const VideoMessagePicture &outer,
		const VideoMessagePicture &inner) {
	if (outer.size < 1. - kCoveredLimit) {
		return false;
	}
	const auto box = QRectF(-1., -1., 2., 2.);
	const auto edge = VideoMessageOutline(
		inner.weights,
		VideoMessagePictureBox(inner, box));
	for (auto i = 0; i != edge.elementCount(); ++i) {
		const auto point = QPointF(edge.elementAt(i));
		const auto radius = VideoMessageOutlineRadius(
			outer.weights,
			box,
			std::atan2(-point.y(), point.x()));
		if (std::hypot(point.x(), point.y()) > radius + kCoveredLimit) {
			return false;
		}
	}
	return true;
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

const VideoMessageWeights *VideoMessageDrawn::singleOutline() const {
	const auto &[first, second] = pictures;
	const auto &outer = (first.size < second.size) ? second : first;
	const auto &inner = (first.size < second.size) ? first : second;
	return (inner.size <= 0. || Covers(outer, inner))
		? &outer.weights
		: nullptr;
}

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

QRectF VideoMessagePictureBox(
		const VideoMessagePicture &picture,
		const QRectF &box) {
	const auto half = ShortSide(box) / 2.;
	const auto center = box.center() + picture.center * half;
	const auto side = picture.size * 2. * half;
	return QRectF(
		center.x() - side / 2.,
		center.y() - side / 2.,
		side,
		side);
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
				VideoMessagePictureBox(picture, box),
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
				VideoMessagePictureBox(picture, box),
				sources[index],
				picture.weights,
				image,
				frame.size);
		}
	}
	return result;
}

} // namespace HistoryView
