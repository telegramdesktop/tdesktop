/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "settings/sections/settings_dictation_header.h"

#include "history/view/controls/history_view_voice_record_button.h"
#include "lang/lang_keys.h"
#include "ui/effects/animations.h"
#include "ui/effects/drifting_particles.h"
#include "ui/paint/blobs.h"
#include "ui/painter.h"
#include "ui/rp_widget.h"

#include "styles/style_settings.h"

namespace Settings {
namespace {

constexpr auto kBlobMaxLevel = 4.;
constexpr auto kBlobLevelLimit = 2.4;
constexpr auto kGrainsPerLevel = 60.;
constexpr auto kSpeed = 48.;
constexpr auto kBarSamples = 7;
constexpr auto kGrainColumns = 2;
constexpr auto kDetachSpread = 0.18;
constexpr auto kQuickFlightMin = 0.9;
constexpr auto kQuickFlightRange = 0.5;
constexpr auto kOrbitFlightMin = 2.8;
constexpr auto kOrbitFlightRange = 1.2;
constexpr auto kOrbitShare = 0.55;
constexpr auto kLightShare = 0.2;
constexpr auto kLightMix = 0.45;
constexpr auto kMinAlpha = 0.08;
constexpr auto kButtonBreath = 0.012;
constexpr auto kButtonGulp = 0.04;
constexpr auto kGulpGrains = 70.;
constexpr auto kGulpEase = 0.18;
constexpr auto kMicScale = 1.25;
constexpr auto kTextFadeIn = 0.17;
constexpr auto kTextFadeOut = 0.62;
constexpr auto kTextOpacity = 0.85;
constexpr auto kTapeWidths = 4;
constexpr auto kSparkInterval = 0.08;
constexpr auto kSparkLifeMin = 2.8;
constexpr auto kSparkLifeRange = 1.4;
constexpr auto kSparkAppear = 0.35;
constexpr auto kSparkStars = 0.3;
constexpr auto kStarSpin = 1.2;
constexpr auto kLevelsCount = 140;
constexpr auto kNoiseSeed = size_t(0x5eec4);
constexpr auto kNoiseRange = size_t(1) << 24;

struct DustCounts {
	int arriving = 0;
	int swallowing = 0;
};

struct GrainPath {
	float64 radius = 0.;
	float64 angle = 0.;
	float64 swirl = 0.;
	float64 puffAngle = 0.;
	float64 puffLength = 0.;
	bool orbits = false;
};

struct GrainPlace {
	QPointF position;
	float64 radius = 0.;
};

[[nodiscard]] float64 Noise(int a, int b, int salt) {
	return (qHash(qHashMulti(kNoiseSeed, a, b, salt)) % kNoiseRange)
		/ float64(kNoiseRange);
}

[[nodiscard]] std::vector<float64> GenerateLevels() {
	auto random = Ui::ParticlesRandom();
	auto result = std::vector<float64>();
	while (int(result.size()) < kLevelsCount) {
		const auto syllables = 1 + random.index(3);
		const auto loudness = random.value(0.55, 1.);
		for (auto i = 0; i != syllables; ++i) {
			const auto length = 3 + random.index(4);
			const auto peak = loudness * random.value(0.7, 1.);
			for (auto j = 0; j != length; ++j) {
				const auto shape = std::pow(
					std::sin(M_PI * (j + 0.5) / length),
					0.7);
				const auto jitter = random.value(0.82, 1.18);
				result.push_back(std::clamp(peak * shape * jitter, 0.06, 1.));
			}
		}
		const auto pause = 1 + random.index(3);
		for (auto i = 0; i != pause; ++i) {
			result.push_back(random.value(0.04, 0.12));
		}
	}
	return result;
}

[[nodiscard]] QPointF Gravity(QPointF point, float64 time) {
	const auto strength = st::settingsDictationHeaderGravityPull;
	const auto distance = std::max(1., std::hypot(point.x(), point.y()));
	const auto pull = std::min(
		strength * 1.6,
		strength * std::exp(
			(st::settingsDictationHeaderBreakDistance - distance)
				/ st::settingsDictationHeaderGravityReach));
	const auto closeness = pull / strength;
	const auto factor = std::min(pull, distance - 24.) / distance;
	const auto offset = point.y();
	const auto bow = 4.5
		* closeness
		* std::max(0., 1. - offset * offset / (24. * 24.));
	const auto squeeze = 0.12 * std::min(1., closeness) * offset;
	const auto wave = 0.5
		* closeness
		* closeness
		* std::sin(point.y() * 0.18 - time * 9.);
	return {
		point.x() * (1. - factor) + bow + wave,
		point.y() * (1. - factor) - squeeze,
	};
}

[[nodiscard]] GrainPlace PlaceGrain(const GrainPath &path, float64 p) {
	const auto pull = path.orbits
		? (0.1 * p + anim::easeInCubic(0.9, p))
		: (0.12 * p + 0.88 * std::pow(p, 2.2));
	const auto turn = path.orbits
		? (0.85 * p + 0.15 * p * p)
		: std::pow(p, 1.25);
	const auto target = st::settingsDictationHeaderDustTarget;
	const auto radius = target + (path.radius - target) * (1. - pull);
	const auto angle = path.angle + path.swirl * turn;
	const auto puff = path.puffLength * std::sin(M_PI * std::min(1., p / 0.35));
	return {
		.position = QPointF(
			radius * std::cos(angle) + puff * std::cos(path.puffAngle),
			radius * std::sin(angle) + puff * std::sin(path.puffAngle)),
		.radius = radius,
	};
}

void FillGrain(
		QPainter &p,
		QPointF center,
		float64 size,
		float64 alpha,
		const QBrush &brush) {
	if (alpha < kMinAlpha) {
		return;
	}
	p.setOpacity(alpha);
	p.fillRect(
		QRectF(center.x() - size / 2., center.y() - size / 2., size, size),
		brush);
}

[[nodiscard]] QImage PrepareTape(
		const QString &text,
		float64 advance,
		QColor color) {
	const auto &font = st::settingsDictationHeaderFont;
	const auto size = QSize(int(std::ceil(advance)), font->height);
	if (size.isEmpty()) {
		return QImage();
	}
	const auto ratio = style::DevicePixelRatio();
	auto result = QImage(size * ratio, QImage::Format_ARGB32_Premultiplied);
	result.setDevicePixelRatio(ratio);
	result.fill(Qt::transparent);
	{
		auto p = QPainter(&result);
		p.setFont(font);
		p.setPen(color);
		p.drawText(0, font->ascent, text);
	}
	return result;
}

class Header final : public Ui::RpWidget {
public:
	explicit Header(QWidget *parent);

protected:
	void paintEvent(QPaintEvent *e) override;

private:
	void prepare();
	void toggleMotion(bool disabled);
	void tick(crl::time now);
	[[nodiscard]] float64 barHeight(int k, float64 x, float64 at) const;
	void paintBars(QPainter &p) const;
	void paintText(QPainter &p) const;
	void paintButton(QPainter &p);
	[[nodiscard]] DustCounts paintDust(QPainter &p) const;
	void paintGrain(
		QPainter &p,
		int k,
		int j,
		QPointF grid,
		float64 since,
		DustCounts &counts) const;
	void paintSparks(QPainter &p) const;

	const QString _phrase;
	const float64 _scale = 1.;
	const std::vector<float64> _levels;
	const std::unique_ptr<Ui::Paint::Blobs> _blobs;
	const float64 _blobScale = 1.;
	Ui::Animations::Basic _animation;
	QImage _tape;
	QImage _star;
	QPen _barPen;
	QBrush _light;
	QBrush _barsFade;
	QBrush _textFade;
	QRectF _barsRect;
	QRectF _textRect;
	float64 _tapeAdvance = 0.;
	float64 _tapePhase = 0.;
	crl::time _lastTick = 0;
	float64 _time = 0.;
	float64 _gulp = 0.;
	float64 _gulpTarget = 0.;
	float64 _blobTarget = 0.;

};

Header::Header(QWidget *parent)
: RpWidget(parent)
, _phrase(tr::lng_dictation_info_sample(tr::now) + u"  \u00B7  "_q)
, _scale(style::ConvertScaleExact(1.))
, _levels(GenerateLevels())
, _blobs(HistoryView::Controls::MakeVoiceRecordBlobs(kBlobMaxLevel))
, _blobScale(st::settingsDictationHeaderBlobSize / (2. * _blobs->maxRadius()))
, _animation([=](crl::time now) { tick(now); }) {
	resize(width(), st::settingsDictationHeaderHeight);

	rpl::merge(
		widthValue() | rpl::to_empty,
		style::PaletteChanged()
	) | rpl::on_next([=] {
		prepare();
	}, lifetime());

	anim::Disables() | rpl::on_next([=](bool disabled) {
		toggleMotion(disabled);
	}, lifetime());
}

void Header::prepare() {
	const auto accent = st::windowBgActive->c;
	auto tape = accent;
	tape.setAlphaF(accent.alphaF() * kTextOpacity);
	const auto &font = st::settingsDictationHeaderFont;
	auto phrase = _phrase;
	_tapeAdvance = font->metrics().horizontalAdvance(phrase);
	if (const auto limit = width() * kTapeWidths; _tapeAdvance > limit) {
		phrase = font->metrics().elidedText(phrase, Qt::ElideRight, limit);
		_tapeAdvance = font->metrics().horizontalAdvance(phrase);
		if (_tapeAdvance > limit) {
			_tapeAdvance = 0.;
		}
	}
	_tape = PrepareTape(phrase, _tapeAdvance, tape);
	_star = Ui::FourPointStarImage({
		.size = int(std::ceil(
			2. * st::settingsDictationHeaderStarOuterMax * _scale)),
		.color = accent,
	});
	_barPen = QPen(
		accent,
		st::settingsDictationHeaderBarWidth,
		Qt::SolidLine,
		Qt::RoundCap,
		Qt::RoundJoin);
	_light = QBrush(anim::color(accent, QColor(Qt::white), kLightMix));

	const auto background = st::boxBg->c;
	auto clear = background;
	clear.setAlpha(0);

	const auto barsWidth = st::settingsDictationHeaderBarsFade * _scale;
	const auto barsBand = (st::settingsDictationHeaderBarMaxHeight / 2.
		+ st::settingsDictationHeaderBarWidth) * _scale;
	_barsRect = QRectF(
		0.,
		height() / 2 - barsBand,
		barsWidth,
		2. * barsBand);
	auto bars = QLinearGradient(0., 0., barsWidth, 0.);
	bars.setColorAt(0., background);
	bars.setColorAt(1., clear);
	_barsFade = QBrush(bars);

	const auto textLeft = width() / 2
		+ st::settingsDictationHeaderTextStart * _scale;
	_textRect = QRectF(
		textLeft,
		(height() - font->height) / 2,
		width() - textLeft,
		font->height);
	_tapePhase = phrase.isRightToLeft()
		? (kTextFadeOut * _textRect.width())
		: 0.;
	auto text = QLinearGradient(textLeft, 0., width(), 0.);
	text.setColorAt(0., background);
	text.setColorAt(kTextFadeIn, clear);
	text.setColorAt(kTextFadeOut, clear);
	text.setColorAt(1., background);
	_textFade = QBrush(text);
}

void Header::toggleMotion(bool disabled) {
	if (disabled) {
		_animation.stop();
		_time = 0.;
		_gulp = 0.;
		_gulpTarget = 0.;
		_blobTarget = 0.;
	} else {
		_animation.start();
		_lastTick = _animation.started();
	}
	update();
}

void Header::tick(crl::time now) {
	_time = (now - _animation.started()) / 1000.;
	_gulp += (_gulpTarget - _gulp) * kGulpEase;
	_blobs->setLevel(_blobTarget);
	_blobs->updateLevel(now - _lastTick);
	_lastTick = now;
	update();
}

float64 Header::barHeight(int k, float64 x, float64 at) const {
	const auto count = int(_levels.size());
	const auto loudness = _levels[((k % count) + count) % count];
	const auto frequency = 0.6 + 0.7 * Noise(k, 0, 20);
	const auto pulse = 0.5
		+ 0.5 * std::sin(2. * M_PI * (frequency * at + Noise(k, 0, 21)));
	const auto ripple = 0.5 + 0.5 * std::sin(x * 0.04 - at * 3.);
	const auto level = std::min(
		1.,
		loudness * (0.45 + 0.4 * pulse + 0.25 * ripple));
	const auto lowest = st::settingsDictationHeaderBarMinHeight;
	return lowest + (st::settingsDictationHeaderBarMaxHeight - lowest) * level;
}

void Header::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	auto hq = PainterHighQualityEnabler(p);

	const auto center = QPoint(width() / 2, height() / 2);
	auto points = QTransform::fromTranslate(center.x(), center.y());
	points.scale(_scale, _scale);

	p.setTransform(points);
	paintBars(p);
	p.resetTransform();
	paintText(p);
	p.fillRect(_barsRect, _barsFade);
	p.fillRect(_textRect, _textFade);

	p.translate(center);
	paintButton(p);
	if (!_animation.animating()) {
		return;
	}
	p.setTransform(points);
	const auto counts = paintDust(p);
	_blobTarget = std::min(
		kBlobLevelLimit,
		counts.arriving / kGrainsPerLevel);
	_gulpTarget = std::min(1., counts.swallowing / kGulpGrains);
	paintSparks(p);
}

void Header::paintBars(QPainter &p) const {
	const auto step = st::settingsDictationHeaderBarStep;
	const auto stroke = st::settingsDictationHeaderBarWidth;
	const auto shift = _time * kSpeed;
	const auto left = -(width() / 2) / _scale;
	const auto breakX = -st::settingsDictationHeaderBreakDistance;
	const auto first = int(std::floor(shift / step)) + 1;
	const auto last = int(std::floor(
		(breakX - left + shift + stroke) / step));
	auto points = std::array<QPointF, kBarSamples>();
	p.setPen(_barPen);
	p.setBrush(Qt::NoBrush);
	for (auto k = first; k <= last; ++k) {
		const auto x = breakX + shift - k * step;
		const auto bar = barHeight(k, x, _time);
		const auto half = std::max(0., (bar - stroke) / 2.);
		const auto lineX = x + stroke / 2.;
		for (auto i = 0; i != kBarSamples; ++i) {
			const auto y = -half + 2. * half * i / (kBarSamples - 1);
			points[i] = Gravity({ lineX, y }, _time);
		}
		p.drawPolyline(points.data(), kBarSamples);
	}
}

void Header::paintText(QPainter &p) const {
	if (_tape.isNull() || _tapeAdvance <= 0.) {
		return;
	}
	const auto offset = std::fmod(
		_time * kSpeed * _scale + _tapePhase,
		_tapeAdvance);
	const auto ratio = _tape.devicePixelRatio();
	const auto size = _tape.deviceIndependentSize();
	const auto from = _textRect.x() + offset - _tapeAdvance;
	for (auto x = from; x < _textRect.right(); x += _tapeAdvance) {
		const auto copy = QRectF(QPointF(x, _textRect.y()), size);
		const auto visible = copy.intersected(_textRect);
		if (visible.isEmpty()) {
			continue;
		}
		p.drawImage(
			visible,
			_tape,
			QRectF(
				(visible.x() - x) * ratio,
				0.,
				visible.width() * ratio,
				_tape.height()));
	}
}

void Header::paintButton(QPainter &p) {
	_blobs->paint(p, st::windowBgActive->b, _blobScale);

	const auto scale = 1.
		+ kButtonBreath * std::sin(M_PI * _time)
		- kButtonGulp * _gulp;
	const auto &icon = st::settingsDictationArt;
	const auto circle = icon.size().grownBy(st::settingsAgeVerifyIconPadding);
	const auto radius = circle.width() * scale / 2.;
	p.setPen(Qt::NoPen);
	p.setBrush(st::windowBgActive);
	p.drawEllipse(QPointF(), radius, radius);

	p.scale(scale * kMicScale, scale * kMicScale);
	icon.fill(
		p,
		QRect(QPoint(-icon.width() / 2, -icon.height() / 2), icon.size()));
}

DustCounts Header::paintDust(QPainter &p) const {
	const auto step = st::settingsDictationHeaderBarStep;
	const auto cell = st::settingsDictationHeaderGrainCell;
	const auto breakX = -st::settingsDictationHeaderBreakDistance;
	const auto shift = _time * kSpeed;
	const auto lifetime = kDetachSpread + kOrbitFlightMin + kOrbitFlightRange;
	const auto first = int(std::ceil((shift - lifetime * kSpeed) / step));
	const auto last = int(std::floor(shift / step));
	auto result = DustCounts();
	for (auto k = first; k <= last; ++k) {
		const auto since = (shift - k * step) / kSpeed;
		const auto bar = barHeight(k, breakX, _time - since);
		const auto rows = std::max(2, int(std::round(bar / cell)));
		const auto top = -rows * cell / 2.;
		for (auto j = 0; j != rows * kGrainColumns; ++j) {
			const auto grid = QPointF(
				breakX + (j % kGrainColumns + 0.5) * cell,
				top + (j / kGrainColumns + 0.5) * cell);
			paintGrain(p, k, j, grid, since, result);
		}
	}
	p.setOpacity(1.);
	return result;
}

void Header::paintGrain(
		QPainter &p,
		int k,
		int j,
		QPointF grid,
		float64 since,
		DustCounts &counts) const {
	const auto detach = kDetachSpread * Noise(k, j, 0);
	const auto orbits = (Noise(k, j, 9) < kOrbitShare);
	const auto flight = orbits
		? (kOrbitFlightMin + kOrbitFlightRange * Noise(k, j, 1))
		: (kQuickFlightMin + kQuickFlightRange * Noise(k, j, 1));
	const auto progress = (since - detach) / flight;
	if (progress >= 1.) {
		return;
	} else if (progress < 0.) {
		const auto position = Gravity(
			{ grid.x() + since * kSpeed, grid.y() },
			_time);
		FillGrain(
			p,
			position,
			st::settingsDictationHeaderGrainCell * 1.05,
			1.,
			st::windowBgActive->b);
		return;
	}
	const auto start = Gravity(
		{ grid.x() + detach * kSpeed, grid.y() },
		_time);
	const auto path = GrainPath{
		.radius = std::hypot(start.x(), start.y()),
		.angle = std::atan2(start.y(), start.x()),
		.swirl = (orbits
			? (6. + 3. * Noise(k, j, 3))
			: ((Noise(k, j, 2) < 0.5 ? 1. : -1.)
				* (1.6 + 1.4 * Noise(k, j, 3)))),
		.puffAngle = 2. * M_PI * Noise(k, j, 7),
		.puffLength = 5. + 11. * Noise(k, j, 8),
		.orbits = orbits,
	};
	const auto place = PlaceGrain(path, progress);
	const auto fadeStart = st::settingsDictationHeaderDustFadeStart;
	const auto fadeEnd = st::settingsDictationHeaderDustFadeEnd;
	const auto fade = std::clamp(
		(place.radius - fadeEnd) / (fadeStart - fadeEnd),
		0.,
		1.);
	const auto size = (1. + Noise(k, j, 6))
		* (1. - 0.35 * progress * progress);
	const auto alpha = (0.6 + 0.4 * Noise(k, j, 4)) * fade;
	const auto &brush = (Noise(k, j, 5) < kLightShare)
		? _light
		: st::windowBgActive->b;
	FillGrain(p, place.position, size, alpha, brush);
	if (progress > (orbits ? 0.82 : 0.6)) {
		const auto trail = PlaceGrain(
			path,
			progress - (orbits ? 0.015 : 0.035));
		FillGrain(p, trail.position, size * 0.8, alpha * 0.45, brush);
	}
	if (place.radius < st::settingsDictationHeaderDustArriving) {
		++counts.arriving;
	}
	if (place.radius < fadeStart) {
		++counts.swallowing;
	}
}

void Header::paintSparks(QPainter &p) const {
	const auto lifeMax = kSparkLifeMin + kSparkLifeRange;
	const auto first = int(std::floor((_time - lifeMax) / kSparkInterval));
	const auto last = int(std::floor(_time / kSparkInterval));
	const auto shine = 0.75
		+ 0.25 * std::min(1., _blobTarget / kBlobLevelLimit);
	const auto radiusMin = st::settingsDictationHeaderSparkRadiusMin;
	const auto radiusMax = st::settingsDictationHeaderSparkRadiusMax;
	const auto end = st::settingsDictationHeaderSparkEnd;
	const auto outerMin = st::settingsDictationHeaderStarOuterMin;
	const auto outerMax = st::settingsDictationHeaderStarOuterMax;
	const auto base = p.transform();
	p.setPen(Qt::NoPen);
	p.setBrush(st::windowBgActive);
	for (auto i = first; i <= last; ++i) {
		const auto age = _time - i * kSparkInterval;
		const auto life = kSparkLifeMin + kSparkLifeRange * Noise(i, 0, 30);
		if (age < 0. || age >= life) {
			continue;
		}
		const auto progress = age / life;
		const auto from = radiusMin
			+ (radiusMax - radiusMin) * Noise(i, 0, 31);
		const auto radius = from - (from - end) * std::pow(progress, 1.8);
		const auto angle = 2. * M_PI * Noise(i, 0, 32)
			+ 0.55 * age
			+ 1.8 * std::pow(progress, 2.4);
		const auto appear = std::min(1., age / kSparkAppear);
		const auto swallow = std::clamp((radius - end) / 10., 0., 1.);
		const auto twinkle = 0.75
			+ 0.25 * std::sin(age * 9. + 6. * Noise(i, 0, 33));
		const auto alpha = appear
			* swallow
			* twinkle
			* shine
			* (0.7 + 0.3 * Noise(i, 0, 34));
		if (alpha < kMinAlpha) {
			continue;
		}
		const auto position = QPointF(
			radius * std::cos(angle),
			radius * std::sin(angle) * 0.9);
		p.setOpacity(alpha);
		if (Noise(i, 0, 35) < kSparkStars) {
			const auto outer = (outerMin
				+ (outerMax - outerMin) * Noise(i, 0, 36))
				* (1. - 0.4 * progress);
			p.translate(position);
			p.rotate(qRadiansToDegrees(age * kStarSpin));
			p.drawImage(
				QRectF(-outer, -outer, 2. * outer, 2. * outer),
				_star);
			p.setTransform(base);
		} else {
			const auto size = (1.4 + 1.6 * Noise(i, 0, 36))
				* (1. - 0.35 * progress);
			p.drawEllipse(position, size / 2., size / 2.);
		}
	}
	p.setOpacity(1.);
}

} // namespace

object_ptr<Ui::RpWidget> MakeDictationHeader(not_null<QWidget*> parent) {
	return object_ptr<Header>(parent.get());
}

} // namespace Settings
