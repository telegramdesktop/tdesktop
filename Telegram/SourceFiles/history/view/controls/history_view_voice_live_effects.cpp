/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/controls/history_view_voice_live_effects.h"

#include "ui/effects/animation_value.h"
#include "ui/effects/drifting_particles.h"
#include "ui/effects/premium_3d_support.h"
#include "ui/painter.h"
#include "ui/rect.h"

#include "styles/style_basic.h"
#include "styles/style_chat.h"

namespace HistoryView::Controls {
namespace {

constexpr auto kFadeDuration = crl::time(360);
constexpr auto kWordStagger = crl::time(40);
constexpr auto kStaggerSteps = 5;
constexpr auto kTintHold = crl::time(300);
constexpr auto kTintDuration = crl::time(1500);
constexpr auto kCrossDuration = crl::time(220);
constexpr auto kRevisedOpacity = 0.8;
constexpr auto kCurveX1 = 0.42;
constexpr auto kCurveY1 = 0.;
constexpr auto kCurveX2 = 0.22;
constexpr auto kCurveY2 = 1.;
constexpr auto kSlope = 0.9;
constexpr auto kFrontFrom = -0.35;
constexpr auto kFrontTill = 1.35;
constexpr auto kRevealLag = crl::time(60);
constexpr auto kLightAlpha = 0.14;
constexpr auto kSampleAlpha = 90;
constexpr auto kSampleStep = 0.8;
constexpr auto kOldGrains = 360;
constexpr auto kNewGrains = 300;
constexpr auto kCrumbLife = crl::time(260);
constexpr auto kCrumbLifeSpread = crl::time(300);
constexpr auto kLandLife = crl::time(100);
constexpr auto kLandLifeSpread = crl::time(80);

struct Word {
	uint16 from = 0;
	crl::time start = 0;
	float64 opacity = 0.;
};

[[nodiscard]] int CommonPrefix(const QString &a, const QString &b) {
	const auto limit = int(std::min(a.size(), b.size()));
	auto result = 0;
	while (result < limit && a[result] == b[result]) {
		++result;
	}
	while (result > 0 && result < b.size() && b[result].isLowSurrogate()) {
		--result;
	}
	return result;
}

[[nodiscard]] int ParsedPosition(const Ui::Text::String &text, int position) {
	auto shift = 0;
	for (const auto &modification : text.modifications()) {
		const auto at = modification.position - shift;
		if (position < at) {
			break;
		} else if (position < at + modification.skipped) {
			return modification.position;
		}
		shift += modification.added - modification.skipped;
	}
	return position + shift;
}

[[nodiscard]] int SourcePosition(const Ui::Text::String &text, int position) {
	auto shift = 0;
	for (const auto &modification : text.modifications()) {
		if (position < modification.position) {
			break;
		}
		shift += modification.skipped;
		if (position < modification.position + modification.added) {
			return modification.position + shift;
		}
		shift -= modification.added;
	}
	return position + shift;
}

[[nodiscard]] QStringView FirstWord(const QString &text) {
	auto till = 0;
	while (till < text.size() && !text[till].isSpace()) {
		++till;
	}
	return QStringView(text).left(till);
}

[[nodiscard]] float64 Progress(crl::time passed, crl::time duration) {
	return std::clamp(passed / float64(duration), 0., 1.);
}

[[nodiscard]] float64 FadeOpacity(float64 from, crl::time elapsed) {
	const auto progress = Progress(elapsed, kFadeDuration);
	return from + (1. - from) * anim::easeOutCubic(1., progress);
}

[[nodiscard]] float64 FadeTint(crl::time elapsed) {
	const auto progress = Progress(
		elapsed - kTintHold,
		kTintDuration - kTintHold);
	return progress * progress * (3. - 2. * progress);
}

void Blit(QPainter &p, QPoint origin, const QImage &image, QRect source) {
	if (source.isEmpty()) {
		return;
	}
	const auto ratio = image.devicePixelRatio();
	p.drawImage(
		QRectF(
			QPointF(origin) + QPointF(source.topLeft()) / ratio,
			QSizeF(source.size()) / ratio),
		image,
		source);
}

[[nodiscard]] QRect Beside(const QImage &image, QRect strip, bool after) {
	const auto right = strip.x() + strip.width();
	return after
		? QRect(right, 0, image.width() - right, image.height())
		: QRect(0, 0, strip.x(), image.height());
}

template <typename Callback>
[[nodiscard]] QImage RenderWindow(
		QRect window,
		QRect clip,
		Callback &&callback) {
	const auto ratio = style::DevicePixelRatio();
	auto result = QImage(
		window.size() * ratio,
		QImage::Format_ARGB32_Premultiplied);
	result.setDevicePixelRatio(ratio);
	result.fill(Qt::transparent);
	auto p = QPainter(&result);
	p.setClipRect(clip.isEmpty() ? Rect(window.size()) : clip);
	callback(p, -window.topLeft());
	p.end();
	return result;
}

[[nodiscard]] QImage RenderLiveText(
		const Ui::Text::String &text,
		QRect window,
		const LiveTextPalette &palette,
		QRect clip = QRect()) {
	return RenderWindow(
		window,
		clip,
		[&](QPainter &p, QPoint origin) {
			PaintLiveText(
				p,
				text,
				origin,
				window.width(),
				palette);
		});
}

template <typename Callback>
void EnumerateInk(const QImage &image, int step, Callback &&callback) {
	for (auto y = 0; y < image.height(); y += step) {
		const auto line = reinterpret_cast<const QRgb*>(
			image.constScanLine(y));
		for (auto x = 0; x < image.width(); x += step) {
			if (qAlpha(line[x]) > kSampleAlpha) {
				callback(x, y);
			}
		}
	}
}

template <typename Callback>
void SampleInk(
		const QImage &image,
		int limit,
		Ui::ParticlesRandom &random,
		Callback &&callback) {
	const auto ratio = image.devicePixelRatio();
	const auto step = std::max(int(std::round(ratio * kSampleStep)), 1);
	auto candidates = int64();
	EnumerateInk(image, step, [&](int, int) {
		++candidates;
	});
	auto index = int64();
	auto taken = int64();
	EnumerateInk(image, step, [&](int x, int y) {
		if (index++ * limit < taken * candidates) {
			return;
		}
		++taken;
		const auto jitter = QPointF(
			random.value(-0.5, 0.5),
			random.value(-0.5, 0.5));
		callback((QPointF(x, y) + jitter * step) / ratio);
	});
}

} // namespace

void PaintLiveText(
		QPainter &p,
		const Ui::Text::String &text,
		QPoint position,
		int width,
		const LiveTextPalette &palette) {
	const auto mark = QPen(palette.accent);
	auto colors = std::array{
		Ui::Text::SpecialColor{ &mark, &mark },
	};
	p.setPen(palette.text);
	text.draw(p, {
		.position = position,
		.outerWidth = width,
		.availableWidth = width,
		.colors = colors,
		.useFullWidth = true,
	});
}

LiveTextEffects::LiveTextEffects(Fn<void()> update)
: _update(std::move(update))
, _animation([=](crl::time now) {
	_now = now;
	const auto active = (now < _till);
	if (!active) {
		release();
	}
	_update();
	return active;
}) {
}

bool LiveTextEffects::Replaced(const QString &before, const QString &after) {
	return !after.startsWith(before)
		&& (FirstWord(before).compare(
			FirstWord(after),
			Qt::CaseInsensitive) != 0);
}

void LiveTextEffects::recognized(
		const Ui::Text::String &text,
		const QString &before,
		const QString &after,
		crl::time arrived,
		QRect window,
		const LiveTextPalette &palette) {
	_captured = QImage();
	_window = window;
	_now = crl::now();
	const auto now = _now;
	const auto length = text.length();
	const auto map = [&](int position) {
		return uint16(std::clamp(ParsedPosition(text, position), 0, length));
	};
	const auto inside = after.startsWith(before) ? 1. : kRevisedOpacity;
	auto words = std::vector<Word>();
	auto position = CommonPrefix(before, after);
	while (position > 0 && !after[position - 1].isSpace()) {
		--position;
	}
	while (position < after.size()) {
		const auto step = std::min(int(words.size()), kStaggerSteps);
		words.push_back({
			.from = map(position),
			.start = arrived + kWordStagger * step,
			.opacity = (position < before.size()) ? inside : 0.,
		});
		while (position < after.size() && after[position].isSpace()) {
			++position;
		}
		while (position < after.size()
			&& !after[position].isSpace()) {
			++position;
		}
	}
	const auto boundary = words.empty()
		? uint16(length)
		: words.front().from;
	auto from = boundary;
	for (const auto &cell : _cells) {
		if (cell.range.to <= boundary
			&& cell.start + kTintDuration > now) {
			from = std::min(from, cell.range.from);
		}
	}
	auto letters = text.countLetterRects({ from, uint16(length) }, {
		.geometry = Ui::Text::SimpleGeometry(window.width(), 0, 0, false),
		.clip = window,
		.ratio = float64(style::DevicePixelRatio()),
	});
	ranges::sort(letters, ranges::less(), [](const auto &letter) {
		return letter.range.from;
	});

	auto cells = std::vector<Cell>();
	auto kept = begin(_cells);
	auto word = begin(words);
	for (const auto &letter : letters) {
		const auto range = letter.range;
		const auto rect = letter.rect.intersected(window);
		const auto index = SourcePosition(text, range.from);
		if (rect.isEmpty()
			|| (index >= after.size())
			|| Ui::Text::IsTrimmed(after[index])) {
			continue;
		} else if (range.to > boundary) {
			while (std::next(word) != end(words)
				&& std::next(word)->from <= range.from) {
				++word;
			}
			cells.push_back({
				.range = range,
				.rect = rect,
				.start = word->start,
				.opacity = word->opacity,
			});
			continue;
		}
		while (kept != end(_cells) && kept->range.from < range.from) {
			++kept;
		}
		if (kept != end(_cells)
			&& kept->range == range
			&& kept->start + kTintDuration > now) {
			cells.push_back(*kept);
			cells.back().rect = rect;
		}
	}
	_cells = std::move(cells);
	prepare(text, palette);
}

void LiveTextEffects::prepare(
		const Ui::Text::String &text,
		const LiveTextPalette &palette) {
	if (_cells.empty()) {
		clear();
		return;
	}
	_ink = RenderLiveText(text, _window, palette);
	auto tinted = QRect();
	_till = 0;
	for (const auto &cell : _cells) {
		_till = std::max(_till, cell.start + kTintDuration);
		tinted = tinted.united(cell.rect);
	}
	const auto shift = -_window.topLeft();
	_accent = RenderLiveText(
		text,
		_window,
		{ .text = palette.accent, .accent = palette.accent },
		tinted.translated(shift));
	_mixed = QImage(_ink.size(), QImage::Format_ARGB32_Premultiplied);
	_mixed.setDevicePixelRatio(_ink.devicePixelRatio());
	_layer = _ink.copy();
	auto p = QPainter(&_layer);
	p.setCompositionMode(QPainter::CompositionMode_Clear);
	for (const auto &cell : _cells) {
		p.fillRect(cell.rect.translated(shift), Qt::transparent);
	}
	p.end();
	start();
}

void LiveTextEffects::capture(
		const Ui::Text::String &text,
		QRect window,
		const LiveTextPalette &palette) {
	_replacing = false;
	_capturedWindow = window;
	_captured = RenderLiveText(text, window, palette);
}

void LiveTextEffects::captureShown(
		const Ui::Text::String &text,
		QRect window,
		const LiveTextPalette &palette) {
	const auto field = Rect(window.size());
	_captured = RenderWindow(
		window,
		field,
		[&](QPainter &p, QPoint origin) {
			if (!paint(p, origin, field)) {
				PaintLiveText(
					p,
					text,
					origin,
					window.width(),
					palette);
			}
		});
	_replacing = true;
}

void LiveTextEffects::blend(
		const Ui::Text::String &text,
		QRect window,
		const LiveTextPalette &palette) {
	if (_captured.isNull()) {
		clear();
		return;
	}
	_cells.clear();
	_accent = QImage();
	_mixed = QImage();
	_window = window;
	_ink = RenderLiveText(text, window, palette);
	_now = crl::now();
	if (_replacing) {
		_layer = QImage();
		_till = _now + kCrossDuration;
	} else {
		if (!_capturedWindow.intersects(window)) {
			_capturedWindow.moveTop(window.y());
		}
		_layer = QImage(
			_ink.size().expandedTo(_captured.size()),
			QImage::Format_ARGB32_Premultiplied);
		_layer.setDevicePixelRatio(_ink.devicePixelRatio());
		_till = _now + st::fadeWrapDuration;
	}
	start();
}

void LiveTextEffects::hold(
		const Ui::Text::String &text,
		QRect window,
		const LiveTextPalette &palette) {
	if (!_layer.isNull() || !_captured.isNull()) {
		return;
	}
	_window = window;
	_layer = RenderLiveText(text, window, palette);
}

void LiveTextEffects::unhold() {
	if (_cells.empty() && _captured.isNull()) {
		_layer = QImage();
	}
}

bool LiveTextEffects::paint(QPainter &p, QPoint origin, QRect field) {
	if (!_captured.isNull() && _replacing) {
		paintReplace(p, origin, field);
	} else if (!_captured.isNull()) {
		paintBlend(p, origin, field);
	} else if (!_layer.isNull()) {
		paintCells(p, origin + _window.topLeft());
	} else {
		return false;
	}
	return true;
}

void LiveTextEffects::paintCells(QPainter &p, QPoint position) {
	const auto now = _now;
	const auto ratio = int(_ink.devicePixelRatio());
	const auto opacity = p.opacity();
	p.drawImage(position, _layer);
	const auto pixels = [&](QRect local) {
		return QRect(local.topLeft() * ratio, local.size() * ratio);
	};
	if (!_mixed.isNull()) {
		auto q = QPainter(&_mixed);
		q.setCompositionMode(QPainter::CompositionMode_Source);
		for (const auto &cell : _cells) {
			const auto tint = FadeTint(now - cell.start);
			if (tint >= 1.) {
				continue;
			}
			const auto local = cell.rect.translated(-_window.topLeft());
			q.setOpacity(1.);
			q.drawImage(local, _accent, pixels(local));
			q.setOpacity(tint);
			q.drawImage(local, _ink, pixels(local));
		}
	}
	auto hq = PainterHighQualityEnabler(p);
	for (const auto &cell : _cells) {
		const auto elapsed = now - cell.start;
		const auto shown = FadeOpacity(cell.opacity, elapsed);
		if (shown <= 0.) {
			continue;
		}
		const auto local = cell.rect.translated(-_window.topLeft());
		p.setOpacity(opacity * shown);
		p.drawImage(
			local.translated(position),
			(FadeTint(elapsed) < 1.) ? _mixed : _ink,
			pixels(local));
	}
	p.setOpacity(opacity);
}

void LiveTextEffects::paintBlend(QPainter &p, QPoint origin, QRect field) {
	const auto progress = 1. - Progress(_till - _now, st::fadeWrapDuration);
	const auto top = field.y() - origin.y();
	const auto size = _layer.size() / int(_layer.devicePixelRatio());
	const auto above = std::clamp(_window.y() - top, 0, size.height());
	const auto below = std::clamp(
		rect::bottom(_window) - top,
		0,
		size.height());
	const auto fade = anim::with_alpha(QColor(0, 0, 0), 1. - progress);
	_layer.fill(Qt::transparent);
	auto q = QPainter(&_layer);
	q.setCompositionMode(QPainter::CompositionMode_Source);
	q.drawImage(0, _capturedWindow.y() - top, _captured);
	q.setCompositionMode(QPainter::CompositionMode_DestinationIn);
	q.fillRect(0, 0, size.width(), above, fade);
	q.fillRect(0, below, size.width(), size.height() - below, fade);
	q.setCompositionMode(QPainter::CompositionMode_Source);
	q.setOpacity(progress);
	q.drawImage(0, _window.y() - top, _ink);
	q.end();
	p.drawImage(field.topLeft(), _layer);
}

void LiveTextEffects::paintReplace(QPainter &p, QPoint origin, QRect field) {
	const auto opacity = p.opacity();
	p.setOpacity(opacity * Progress(_till - _now, kCrossDuration));
	p.drawImage(field.topLeft(), _captured);
	p.setOpacity(opacity);
	p.drawImage(origin + _window.topLeft(), _ink);
}

void LiveTextEffects::start() {
	if (!_animation.animating()) {
		_animation.start();
	}
	_update();
}

void LiveTextEffects::release() {
	_cells.clear();
	_ink = QImage();
	_accent = QImage();
	_mixed = QImage();
	_captured = QImage();
	_layer = QImage();
	_till = 0;
}

void LiveTextEffects::clear() {
	_animation.stop();
	release();
}

float64 LiveTextRebuild::Curve(float64 progress) {
	return Ui::Premium::CubicBezier(
		kCurveX1,
		kCurveY1,
		kCurveX2,
		kCurveY2,
		progress);
}

void LiveTextRebuild::capture(
		const Ui::Text::String &text,
		QRect window,
		const LiveTextPalette &palette) {
	_old = RenderLiveText(text, window, palette);
}

void LiveTextRebuild::start(
		const Ui::Text::String &text,
		QRect window,
		const LiveTextPalette &palette,
		const LiveTextSweep &sweep) {
	_fresh = RenderLiveText(text, window, palette);
	_field = sweep.field;
	_origin = sweep.origin;
	_radius = sweep.radius;
	_duration = sweep.duration;
	_rtl = style::RightToLeft();
	_accent = palette.accent;
	const auto ratio = _fresh.devicePixelRatio();
	_layer = QImage(
		_old.size().expandedTo(_fresh.size()),
		QImage::Format_ARGB32_Premultiplied);
	_layer.setDevicePixelRatio(ratio);
	const auto transparent = anim::with_alpha(_accent, 0.);
	_light.setStops({
		{ 0., transparent },
		{ 0.5, anim::with_alpha(_accent, kLightAlpha) },
		{ 1., transparent },
	});
	_tint.setStops({ { 0., transparent }, { 1., _accent } });
	_mask.setStops({ { 0., QColor(0, 0, 0) }, { 1., QColor(0, 0, 0, 0) } });
	const auto bounds = [&](const QImage &image) {
		return QRectF(QPointF(_origin), QSizeF(image.size()) / ratio);
	};
	const auto old = bounds(_old);
	const auto fresh = bounds(_fresh);
	_oldTill = std::max(
		distance(old.bottomLeft()),
		distance(old.bottomRight()));
	_freshFrom = std::min(
		distance(fresh.topLeft()),
		distance(fresh.topRight()));
	prepareGrains();
}

void LiveTextRebuild::prepareGrains() {
	_grains.clear();
	_grains.reserve(kOldGrains + kNewGrains);
	auto random = Ui::ParticlesRandom();
	const auto direction = _rtl ? -1. : 1.;
	const auto scaled = [](float64 value) {
		return style::ConvertScaleExact(value);
	};
	const auto lifetime = [&](
			crl::time start,
			crl::time life,
			crl::time spread) {
		return std::min(
			life + crl::time(random.value() * spread),
			_duration - start);
	};
	SampleInk(_old, kOldGrains, random, [&](QPointF point) {
		const auto from = point + QPointF(_origin);
		const auto start = reached(distance(from));
		const auto life = lifetime(start, kCrumbLife, kCrumbLifeSpread);
		const auto velocity = QPointF(
			direction * scaled(10. + random.value() * 34.),
			-scaled(6. + random.value() * 20.));
		_grains.push_back({
			.from = from,
			.to = from + velocity * (life / 1000.),
			.start = start,
			.life = life,
		});
	});
	SampleInk(_fresh, kNewGrains, random, [&](QPointF point) {
		const auto to = point + QPointF(_origin);
		const auto start = reached(distance(to));
		const auto offset = QPointF(
			direction * scaled(6. + random.value() * 16.),
			scaled(random.value(-7., 7.)));
		_grains.push_back({
			.from = to + offset,
			.to = to,
			.start = start,
			.life = lifetime(start, kLandLife, kLandLifeSpread),
			.converge = true,
		});
	});
}

bool LiveTextRebuild::paint(
		QPainter &p,
		QRect field,
		QRect clip,
		crl::time elapsed) {
	if (_layer.isNull()) {
		return false;
	}
	const auto soft = float64(st::textRevealGradient);
	const auto position = QPointF(field.topLeft());
	const auto front = edge(elapsed);
	const auto reveal = edge(elapsed - kRevealLag);
	place(_light, front - 2 * soft, front + 2 * soft, position);
	{
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		p.setBrush(_light);
		p.drawRoundedRect(field, _radius, _radius);
	}
	const auto origin = field.topLeft() + _origin;
	const auto shift = -QPointF(_origin);
	const auto ratio = _layer.devicePixelRatio();
	const auto logical = [&](QRect strip) {
		return QRectF(
			QPointF(strip.topLeft()) / ratio,
			QSizeF(strip.size()) / ratio);
	};
	p.setClipRect(clip);
	if (front < _oldTill) {
		const auto strip = band(_old, front, front + soft);
		Blit(p, origin, _old, Beside(_old, strip, !_rtl));
		if (!strip.isEmpty()) {
			auto q = QPainter(&_layer);
			q.setCompositionMode(QPainter::CompositionMode_Source);
			q.drawImage(logical(strip), _old, strip);
			q.setCompositionMode(QPainter::CompositionMode_DestinationIn);
			place(_mask, front + soft, front, shift);
			q.fillRect(logical(strip), _mask);
			q.end();
			Blit(p, origin, _layer, strip);
		}
	}
	if (reveal > _freshFrom) {
		const auto strip = band(_fresh, reveal - 2 * soft, reveal);
		Blit(p, origin, _fresh, Beside(_fresh, strip, _rtl));
		if (!strip.isEmpty()) {
			auto q = QPainter(&_layer);
			q.setCompositionMode(QPainter::CompositionMode_Source);
			q.drawImage(logical(strip), _fresh, strip);
			q.setCompositionMode(QPainter::CompositionMode_SourceAtop);
			place(_tint, reveal - 2 * soft, reveal, shift);
			q.fillRect(logical(strip), _tint);
			q.setCompositionMode(QPainter::CompositionMode_DestinationIn);
			place(_mask, reveal - soft, reveal, shift);
			q.fillRect(logical(strip), _mask);
			q.end();
			Blit(p, origin, _layer, strip);
		}
	}
	paintGrains(
		p,
		QRect(clip.x(), field.y(), clip.width(), field.height()),
		position,
		elapsed);
	return true;
}

void LiveTextRebuild::paintGrains(
		QPainter &p,
		QRect clip,
		QPointF position,
		crl::time elapsed) const {
	p.setClipRect(clip);
	auto hq = PainterHighQualityEnabler(p);
	const auto opacity = p.opacity();
	const auto size = QSizeF(st::lineWidth, st::lineWidth);
	for (const auto &grain : _grains) {
		const auto age = elapsed - grain.start;
		if (age < 0 || age >= grain.life) {
			continue;
		}
		const auto progress = age / float64(grain.life);
		const auto moved = grain.converge
			? anim::easeOutCubic(1., progress)
			: progress;
		const auto at = grain.from + (grain.to - grain.from) * moved;
		p.setOpacity(opacity * (1. - progress));
		p.fillRect(QRectF(position + at, size), _accent);
	}
	p.setOpacity(opacity);
}

void LiveTextRebuild::clear() {
	_old = QImage();
	_fresh = QImage();
	_layer = QImage();
	_grains.clear();
}

float64 LiveTextRebuild::distance(QPointF point) const {
	const auto x = _rtl ? (_field.width() - point.x()) : point.x();
	return x + kSlope * (point.y() - _field.height() / 2.);
}

float64 LiveTextRebuild::edge(crl::time elapsed) const {
	const auto progress = Curve(elapsed / float64(_duration - kRevealLag));
	return _field.width() * (kFrontFrom + (kFrontTill - kFrontFrom) * progress);
}

QRect LiveTextRebuild::band(
		const QImage &image,
		float64 from,
		float64 till) const {
	const auto ratio = image.devicePixelRatio();
	const auto top = _origin.y() - _field.height() / 2.;
	const auto bottom = top + image.height() / ratio;
	auto left = from - kSlope * bottom;
	auto right = till - kSlope * top;
	if (_rtl) {
		const auto width = float64(_field.width());
		std::tie(left, right) = std::pair(width - right, width - left);
	}
	const auto pixel = [&](float64 x) {
		return (x - _origin.x()) * ratio;
	};
	const auto x0 = std::clamp(
		int(std::floor(pixel(left))),
		0,
		image.width());
	const auto x1 = std::clamp(
		int(std::ceil(pixel(right))),
		x0,
		image.width());
	return QRect(x0, 0, x1 - x0, image.height());
}

crl::time LiveTextRebuild::reached(float64 distance) const {
	const auto progress = (distance / _field.width() - kFrontFrom)
		/ (kFrontTill - kFrontFrom);
	return crl::time((_duration - kRevealLag) * Ui::Premium::CubicBezier(
		kCurveY1,
		kCurveX1,
		kCurveY2,
		kCurveX2,
		progress));
}

void LiveTextRebuild::place(
		QLinearGradient &gradient,
		float64 from,
		float64 till,
		QPointF shift) const {
	const auto start = shift + QPointF(
		_rtl ? (_field.width() - from) : from,
		_field.height() / 2.);
	const auto length = (till - from) / (1. + kSlope * kSlope);
	gradient.setStart(start);
	gradient.setFinalStop(
		start + QPointF(_rtl ? -length : length, kSlope * length));
}

} // namespace HistoryView::Controls
