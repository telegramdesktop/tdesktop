/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "ui/effects/skeleton_label.h"

#include "ui/widgets/labels.h"
#include "ui/painter.h"

namespace Ui::Skeleton {
namespace {

constexpr auto kSlideDuration = crl::time(1000);
constexpr auto kWaitDuration = crl::time(1000);
constexpr auto kFullDuration = kSlideDuration + kWaitDuration;
constexpr auto kBaseAlpha = 0.5;
constexpr auto kGradientAlpha = 0.2;

[[nodiscard]] QColor ColorWithAlpha(
		const style::color &color,
		float64 alpha) {
	auto result = color->c;
	result.setAlphaF(result.alphaF() * alpha);
	return result;
}

} // namespace

Label::Label(not_null<FlatLabel*> label)
: _label(label)
, _animation([=] { _label->update(); }) {
	const auto filter = [=](not_null<QEvent*> e) {
		return (_active && e->type() == QEvent::Paint)
			? paint()
			: base::EventFilterResult::Continue;
	};
	base::install_event_filter(_label, filter, _lifetime);
	_label->sizeValue(
	) | rpl::on_next([=](QSize) {
		if (_active) {
			recompute();
		}
	}, _lifetime);
}

void Label::start() {
	_active = true;
	recompute();
	_animation.start();
	_label->update();
}

void Label::stop() {
	_active = false;
	_animation.stop();
	_label->update();
}

bool Label::active() const {
	return _active;
}

void Label::recompute() {
	_lineWidths = _label->countLineWidths();
}

base::EventFilterResult Label::paint() {
	if (_lineWidths.empty()) {
		return base::EventFilterResult::Cancel;
	}
	auto p = QPainter(_label);
	auto hq = PainterHighQualityEnabler(p);

	const auto &st = _label->st();
	const auto lineHeight = st.style.lineHeight
		? st.style.lineHeight
		: st.style.font->height;
	const auto thickness = st.style.font->height / 2;
	const auto radius = thickness / 2.;
	const auto left = st.margin.left();
	const auto textWidth = _label->width()
		- st.margin.left()
		- st.margin.right();
	const auto baseColor = ColorWithAlpha(
		st::windowSubTextFg,
		kBaseAlpha);

	const auto now = crl::now();
	const auto period = now % kFullDuration;
	const auto gradientActive = (period < kSlideDuration);

	p.setPen(Qt::NoPen);
	if (gradientActive) {
		const auto progress = period
			/ float64(kSlideDuration);
		const auto gradientWidth = textWidth;
		const auto gradientStart = anim::interpolate(
			left - gradientWidth,
			left + textWidth,
			progress);
		auto gradient = QLinearGradient(
			gradientStart,
			0,
			gradientStart + gradientWidth,
			0);
		const auto centerColor = ColorWithAlpha(
			st::windowSubTextFg,
			kGradientAlpha);
		gradient.setStops({
			{ 0., baseColor },
			{ 0.5, centerColor },
			{ 1., baseColor },
		});
		p.setBrush(gradient);
	} else {
		p.setBrush(baseColor);
	}
	auto lineTop = st.margin.top();
	for (const auto lineWidth : _lineWidths) {
		if (lineWidth <= 0) {
			lineTop += lineHeight;
			continue;
		}
		const auto rect = QRectF(
			left,
			lineTop + (lineHeight - thickness) / 2.,
			lineWidth,
			thickness);
		p.drawRoundedRect(rect, radius, radius);
		lineTop += lineHeight;
	}
	return base::EventFilterResult::Cancel;
}

} // namespace Ui::Skeleton
