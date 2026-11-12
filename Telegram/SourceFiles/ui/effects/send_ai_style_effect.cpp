/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "ui/effects/send_ai_style_effect.h"

#include "ui/painter.h"
#include "ui/power_saving.h"

#include <QtCore/QtMath>

namespace Ui {
namespace {

constexpr auto kStarsPeriod = crl::time(1600);
constexpr auto kStarFadeIn = crl::time(170);
constexpr auto kStarFadeOut = crl::time(120);
constexpr auto kStarsHideDuration = crl::time(120);
constexpr auto kProgressFadeIn = crl::time(270);
constexpr auto kProgressRamp = crl::time(270);
constexpr auto kProgressEase = crl::time(300);
constexpr auto kProgressFadeOut = crl::time(300);
constexpr auto kSparkleInterval = crl::time(70);
constexpr auto kSparkleLifetime = crl::time(350);

constexpr auto kStarCorner = 0.8;
constexpr auto kStarAppearScale = 0.5;
constexpr auto kStarVanishScale = 0.7;
constexpr auto kSmallStar = 0.09;
constexpr auto kLargeStar = 0.15;
constexpr auto kScheduleStarsRadius = 0.875;
constexpr auto kPaidStarsClearance = 0.025;
constexpr auto kRingRadius = 0.89;
constexpr auto kRingStroke = 0.065;
constexpr auto kHeadExtent = 0.11;
constexpr auto kHeadStroke = 1.2;
constexpr auto kTailDegrees = 90.;
constexpr auto kFaintOpacity = 0.25;
constexpr auto kStartAngle = 180.;
constexpr auto kRampSpeed = 440.;
constexpr auto kSteadySpeed = 360.;
constexpr auto kFadeOutSpeedRatio = 240. / 360.;
constexpr auto kSparkleSize = 0.07;
constexpr auto kSparkleShrink = 0.4;
constexpr auto kSparkleRadius = 0.8;
constexpr auto kSparkleDriftMin = 0.08;
constexpr auto kSparkleDriftMax = 0.15;
constexpr auto kSpritesLimit = 8;

struct StarSlot {
	float64 x = 0.;
	float64 y = 0.;
	float64 size = 0.;
	float64 opacity = 1.;
	crl::time start = 0;
	crl::time life = 0;
	bool still = false;
};

constexpr auto kStarSlots = std::array{
	StarSlot{
		.x = -0.68,
		.y = -0.31,
		.size = kSmallStar,
		.start = 0,
		.life = 900,
		.still = true,
	},
	StarSlot{
		.x = -0.32,
		.y = 0.72,
		.size = kLargeStar,
		.start = 350,
		.life = 800,
		.still = true,
	},
	StarSlot{
		.x = 0.72,
		.y = 0.12,
		.size = kSmallStar,
		.opacity = 0.5,
		.start = 1000,
		.life = 750,
	},
};

struct StarFrame {
	float64 opacity = 0.;
	float64 scale = 0.;
};

struct StarPlace {
	QPointF center;
	float64 size = 0.;
};

struct ProgressFrame {
	float64 angle = 0.;
	float64 speed = 0.;
	float64 opacity = 0.;
};

[[nodiscard]] bool Still() {
	return anim::Disabled() || PowerSaving::On(PowerSaving::kChatEffects);
}

[[nodiscard]] float64 EaseOut(float64 progress) {
	const auto left = 1. - progress;
	return 1. - left * left * left;
}

[[nodiscard]] StarFrame ComputeStar(const StarSlot &slot, crl::time elapsed) {
	const auto local = elapsed - slot.start;
	if (local < 0) {
		return {};
	}
	const auto age = local % kStarsPeriod;
	if (age >= slot.life) {
		return {};
	} else if (age < kStarFadeIn) {
		const auto shown = EaseOut(age / float64(kStarFadeIn));
		return {
			.opacity = shown,
			.scale = kStarAppearScale + (1. - kStarAppearScale) * shown,
		};
	}
	const auto left = slot.life - age;
	if (left < kStarFadeOut) {
		const auto shown = left / float64(kStarFadeOut);
		return {
			.opacity = shown,
			.scale = kStarVanishScale + (1. - kStarVanishScale) * shown,
		};
	}
	return { .opacity = 1., .scale = 1. };
}

[[nodiscard]] std::optional<StarPlace> FitStar(
		QPointF center,
		float64 size,
		float64 room,
		float64 diameter) {
	const auto fitted = std::min(
		size,
		room - 2. * kPaidStarsClearance * diameter);
	if (fitted <= 0.) {
		return std::nullopt;
	}
	return StarPlace{ .center = center, .size = fitted };
}

[[nodiscard]] std::optional<StarPlace> PlacePaidStar(
		const SendAiStyleEffect::Layout &layout,
		int index) {
	const auto &bounds = layout.bounds;
	const auto &pill = layout.pill;
	const auto size = kStarSlots[index].size * layout.diameter;
	const auto middle = bounds.center();
	switch (index) {
	case 0:
		return FitStar(
			QPointF(middle.x(), (bounds.top() + pill.top()) / 2.),
			size,
			pill.top() - bounds.top(),
			layout.diameter);
	case 1:
		return FitStar(
			QPointF(middle.x(), (pill.bottom() + bounds.bottom()) / 2.),
			size,
			bounds.bottom() - pill.bottom(),
			layout.diameter);
	}
	return FitStar(
		QPointF((pill.right() + bounds.right()) / 2., middle.y()),
		size,
		bounds.right() - pill.right(),
		layout.diameter);
}

[[nodiscard]] std::optional<StarPlace> PlaceStar(
		const SendAiStyleEffect::Layout &layout,
		int index) {
	using Placement = SendAiStyleEffect::Placement;
	const auto &slot = kStarSlots[index];
	const auto center = layout.icon.center();
	const auto radius = layout.diameter / 2.;
	const auto offset = QPointF(slot.x, slot.y);
	switch (layout.placement) {
	case Placement::Send:
		return StarPlace{
			.center = center + offset * radius,
			.size = slot.size * layout.diameter,
		};
	case Placement::Schedule: {
		const auto distance = kScheduleStarsRadius * radius;
		return StarPlace{
			.center = center + offset * (distance / std::hypot(slot.x, slot.y)),
			.size = kSmallStar * layout.diameter,
		};
	}
	case Placement::Paid:
		return PlacePaidStar(layout, index);
	}
	Unexpected("Placement in PlaceStar.");
}

[[nodiscard]] ProgressFrame ComputeRunning(crl::time elapsed) {
	const auto ramp = kProgressRamp / 1000.;
	const auto ease = kProgressEase / 1000.;
	const auto clamped = std::max(elapsed, crl::time(0));
	const auto time = clamped / 1000.;
	const auto rampAngle = kRampSpeed * ramp / 2.;
	const auto easeAngle = (kRampSpeed + kSteadySpeed) * ease / 2.;
	const auto opacity = EaseOut(
		std::min(clamped / float64(kProgressFadeIn), 1.));
	if (time < ramp) {
		return {
			.angle = kStartAngle + kRampSpeed * time * time / (2. * ramp),
			.speed = kRampSpeed * time / ramp,
			.opacity = opacity,
		};
	} else if (time < ramp + ease) {
		const auto delta = time - ramp;
		const auto change = kSteadySpeed - kRampSpeed;
		return {
			.angle = kStartAngle
				+ rampAngle
				+ kRampSpeed * delta
				+ change * delta * delta / (2. * ease),
			.speed = kRampSpeed + change * delta / ease,
			.opacity = opacity,
		};
	}
	const auto delta = time - ramp - ease;
	return {
		.angle = kStartAngle + rampAngle + easeAngle + kSteadySpeed * delta,
		.speed = kSteadySpeed,
		.opacity = opacity,
	};
}

[[nodiscard]] ProgressFrame ComputeStopping(
		ProgressFrame from,
		crl::time elapsed) {
	const auto duration = kProgressFadeOut / 1000.;
	const auto time = std::clamp(elapsed / 1000., 0., duration);
	const auto change = from.speed * (kFadeOutSpeedRatio - 1.);
	return {
		.angle = from.angle
			+ from.speed * time
			+ change * time * time / (2. * duration),
		.speed = from.speed + change * time / duration,
		.opacity = from.opacity * (1. - time / duration),
	};
}

[[nodiscard]] ProgressFrame ComputeProgress(
		crl::time started,
		crl::time stopped,
		crl::time now) {
	return stopped
		? ComputeStopping(ComputeRunning(stopped - started), now - stopped)
		: ComputeRunning(now - started);
}

[[nodiscard]] int ArcAngle(float64 degrees) {
	return int(std::round(degrees * 16.));
}

[[nodiscard]] QRectF CenteredSquare(QPointF center, float64 size) {
	return QRectF(
		center.x() - size / 2.,
		center.y() - size / 2.,
		size,
		size);
}

} // namespace

SendAiStyleEffect::SendAiStyleEffect(Fn<void()> update)
: _update(std::move(update))
, _animation([=](crl::time now) { return tick(now); }) {
}

void SendAiStyleEffect::setStars(bool shown) {
	if (_starsShown == shown) {
		return;
	}
	_starsShown = shown;
	if (shown) {
		PowerSaving::Changes() | rpl::on_next([=] {
			_update();
		}, _starsLifetime);
	} else {
		_starsLifetime.destroy();
	}
	refresh(crl::now());
	_update();
}

void SendAiStyleEffect::startProgress() {
	_progressStarted = crl::now();
	_progressStopped = 0;
	_sparklesGenerated = 0;
	refresh(_progressStarted);
	_update();
}

crl::time SendAiStyleEffect::stopProgress() {
	if (!_progressStarted) {
		return 0;
	}
	const auto now = crl::now();
	if (_progressStopped) {
		return std::max(
			_progressStopped + kProgressFadeOut - now,
			crl::time(0));
	}
	refreshSparkles(now);
	_progressStopped = now;
	_update();
	return kProgressFadeOut;
}

void SendAiStyleEffect::reset() {
	_progressStarted = _progressStopped = 0;
	_starsShown = _starsActive = false;
	_starsFrom = _starsTo = 0.;
	_starsLifetime.destroy();
	_animation.stop();
	_update();
}

float64 SendAiStyleEffect::progressOpacity() const {
	return _progressStarted
		? ComputeProgress(
			_progressStarted,
			_progressStopped,
			crl::now()).opacity
		: 0.;
}

void SendAiStyleEffect::paint(QPainter &p, const Layout &layout) {
	if (layout.diameter <= 0.) {
		return;
	}
	const auto now = crl::now();
	refresh(now);
	_painted = true;
	_starsVisible = layout.stars;
	{
		auto hq = PainterHighQualityEnabler(p);
		paintStars(p, layout, now);
		paintProgress(p, layout, now);
	}
	if (!_animation.animating() && animating(now)) {
		_animation.start();
	}
}

bool SendAiStyleEffect::tick(crl::time now) {
	if (!base::take(_painted)) {
		return false;
	}
	refresh(now);
	_update();
	return animating(now);
}

bool SendAiStyleEffect::animating(crl::time now) const {
	if (_progressStarted) {
		return true;
	} else if (!_starsVisible) {
		return false;
	} else if (now < _starsChanged + kStarsHideDuration) {
		return true;
	}
	return (_starsTo > 0.) && !Still();
}

void SendAiStyleEffect::refresh(crl::time now) {
	if (_progressStopped && now >= _progressStopped + kProgressFadeOut) {
		_progressStarted = _progressStopped = 0;
	}
	refreshStars(now);
	refreshSparkles(now);
}

void SendAiStyleEffect::refreshStars(crl::time now) {
	const auto active = _starsShown && !_progressStarted;
	if (_starsActive == active) {
		return;
	}
	_starsActive = active;
	const auto current = starsOpacity(now);
	if (active && current <= 0.) {
		_starsStarted = now;
		_starsFrom = _starsTo = 1.;
	} else if (Still()) {
		_starsFrom = _starsTo = active ? 1. : 0.;
	} else {
		_starsFrom = current;
		_starsTo = active ? 1. : 0.;
		_starsChanged = now;
	}
}

void SendAiStyleEffect::refreshSparkles(crl::time now) {
	if (!_progressStarted) {
		return;
	}
	const auto till = _progressStopped
		? std::min(now, _progressStopped)
		: now;
	const auto last = (till - _progressStarted) / kSparkleInterval;
	const auto first = std::max(
		_sparklesGenerated + 1,
		last - kSparklesMax + 1);
	for (auto index = first; index <= last; ++index) {
		auto &sparkle = _sparkles[index % kSparklesMax];
		sparkle.drift = _random.value(kSparkleDriftMin, kSparkleDriftMax);
		sparkle.direction = _random.value(0., M_PI / 2.);
	}
	_sparklesGenerated = std::max(_sparklesGenerated, last);
}

float64 SendAiStyleEffect::starsOpacity(crl::time now) const {
	const auto progress = std::clamp(
		(now - _starsChanged) / float64(kStarsHideDuration),
		0.,
		1.);
	return _starsFrom + (_starsTo - _starsFrom) * progress;
}

void SendAiStyleEffect::paintStars(
		QPainter &p,
		const Layout &layout,
		crl::time now) {
	const auto shown = starsOpacity(now);
	if (!layout.stars || shown <= 0.) {
		return;
	}
	const auto still = Still();
	const auto elapsed = now - _starsStarted;
	const auto was = p.opacity();
	for (auto i = 0; i != int(kStarSlots.size()); ++i) {
		const auto &slot = kStarSlots[i];
		const auto frame = still
			? StarFrame{ .opacity = slot.still ? 1. : 0., .scale = 1. }
			: ComputeStar(slot, elapsed);
		if (frame.opacity <= 0.) {
			continue;
		}
		const auto place = PlaceStar(layout, i);
		if (!place) {
			continue;
		}
		const auto &image = sprite(place->size, layout.color);
		p.setOpacity(was * shown * slot.opacity * frame.opacity);
		p.drawImage(
			CenteredSquare(place->center, place->size * frame.scale),
			image);
	}
	p.setOpacity(was);
}

void SendAiStyleEffect::paintProgress(
		QPainter &p,
		const Layout &layout,
		crl::time now) {
	if (!_progressStarted) {
		return;
	}
	const auto frame = ComputeProgress(
		_progressStarted,
		_progressStopped,
		now);
	if (frame.opacity <= 0.) {
		return;
	}
	const auto center = layout.icon.center();
	const auto radius = layout.diameter / 2. * kRingRadius;
	const auto stroke = layout.diameter * kRingStroke;
	const auto ring = CenteredSquare(center, 2. * radius);

	auto faint = layout.color;
	faint.setAlphaF(faint.alphaF() * kFaintOpacity * frame.opacity);
	p.setBrush(Qt::NoBrush);
	p.setPen(QPen(faint, stroke));
	p.drawEllipse(ring);

	const auto start = 90. - std::fmod(frame.angle, 360.);
	auto head = layout.color;
	head.setAlphaF(head.alphaF() * frame.opacity);
	auto tail = head;
	tail.setAlpha(0);
	auto gradient = QConicalGradient(center, start);
	gradient.setColorAt(0., head);
	gradient.setColorAt(kTailDegrees / 360., tail);
	gradient.setColorAt(1., tail);
	p.setPen(QPen(QBrush(gradient), stroke, Qt::SolidLine, Qt::FlatCap));
	p.drawArc(ring, ArcAngle(start), ArcAngle(kTailDegrees));

	const auto headStroke = stroke * kHeadStroke;
	const auto headArc = std::max(
		layout.diameter * kHeadExtent - headStroke,
		0.) / radius * 180. / M_PI;
	p.setPen(QPen(head, headStroke, Qt::SolidLine, Qt::RoundCap));
	p.drawArc(ring, ArcAngle(start), std::max(ArcAngle(headArc), 1));

	paintSparkles(p, layout, frame.opacity, now);
}

void SendAiStyleEffect::paintSparkles(
		QPainter &p,
		const Layout &layout,
		float64 opacity,
		crl::time now) {
	const auto till = _progressStopped
		? std::min(now, _progressStopped)
		: now;
	const auto last = (till - _progressStarted) / kSparkleInterval;
	const auto center = layout.icon.center();
	const auto radius = layout.diameter / 2.;
	const auto size = kSparkleSize * layout.diameter;
	const auto &image = sprite(size, layout.color);
	const auto was = p.opacity();
	const auto first = std::max(last - kSparklesMax + 1, crl::time(1));
	for (auto index = first; index <= last; ++index) {
		const auto born = index * kSparkleInterval;
		const auto age = now - _progressStarted - born;
		if (age < 0 || age >= kSparkleLifetime) {
			continue;
		}
		const auto progress = age / float64(kSparkleLifetime);
		const auto &sparkle = _sparkles[index % kSparklesMax];
		const auto angle = ComputeRunning(born).angle * M_PI / 180.;
		const auto outward = QPointF(std::sin(angle), -std::cos(angle));
		const auto forward = QPointF(std::cos(angle), std::sin(angle));
		const auto drift = sparkle.drift * radius * progress;
		const auto position = center
			+ outward * (kSparkleRadius * radius
				- drift * std::cos(sparkle.direction))
			- forward * (drift * std::sin(sparkle.direction));
		p.setOpacity(was * opacity * (1. - progress));
		p.drawImage(
			CenteredSquare(position, size * (1. - kSparkleShrink * progress)),
			image);
	}
	p.setOpacity(was);
}

const QImage &SendAiStyleEffect::sprite(float64 size, const QColor &color) {
	const auto rounded = std::max(int(std::ceil(size)), 1);
	const auto ratio = style::DevicePixelRatio();
	for (const auto &entry : _sprites) {
		if (entry.size == rounded
			&& entry.ratio == ratio
			&& entry.color == color) {
			return entry.image;
		}
	}
	std::erase_if(_sprites, [&](const Sprite &entry) {
		return (entry.ratio != ratio) || (entry.color != color);
	});
	if (int(_sprites.size()) >= kSpritesLimit) {
		_sprites.erase(begin(_sprites));
	}
	_sprites.push_back({
		.image = FourPointStarImage({
			.size = rounded,
			.corner = kStarCorner,
			.color = color,
		}),
		.color = color,
		.size = rounded,
		.ratio = ratio,
	});
	return _sprites.back().image;
}

} // namespace Ui
