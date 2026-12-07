/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/history_view_settings_preview_shadow.h"

#include "ui/effects/animation_value.h"
#include "ui/image/image_prepare.h"
#include "ui/widgets/shadow.h"
#include "ui/painter.h"

#include "styles/style_history_view_settings_preview.h"
#include "styles/style_layers.h"

#include <QtGui/QPainterPath>

namespace HistoryView {

float64 SettingsPreviewShadow::Frame::phase(
		float64 start,
		float64 end) const {
	const auto t = (progress - start) / (end - start);
	return anim::easeOutCubic(1., std::clamp(t, 0., 1.));
}

void SettingsPreviewShadow::Frame::transform(QPainter &p) const {
	const auto bud = phase(0., 0.34);
	const auto spread = phase(0.34, 0.69);
	const auto settle = phase(0.69, 1.);
	const auto sx = 0.055 + 0.305 * bud + 0.58 * spread + 0.06 * settle;
	const auto sy = 0.17 + 0.39 * bud + 0.32 * spread + 0.12 * settle;
	p.translate(tip);
	p.scale(sx, sy);
	p.translate(-tip);
	p.setOpacity(bud);
}

QPainterPath SettingsPreviewShadow::Frame::paint(
		QPainter &p,
		float64 rounding) const {
	auto body = QPainterPath();
	const auto rect = QRectF(inner);
	body.addRoundedRect(rect, rounding, rounding);
	p.drawPath(body);
	const auto baseY = tip.y() ? rect.bottom() : rect.top();
	const auto x = float64(tip.x());
	const QPointF tail[] = {
		{ x - arrow, baseY },
		tip,
		{ x + arrow, baseY },
	};
	p.drawConvexPolygon(tail, 3);
	return body;
}

void SettingsPreviewShadow::Frame::paintSnapshot(
		QPainter &p,
		const QPixmap &snapshot,
		QPoint position) const {
	auto hq = PainterHighQualityEnabler(p);
	transform(p);
	p.setBrush(st::boxBg);
	p.setPen(Qt::NoPen);
	const auto body = paint(p, radius);
	if (progress > 0.48) {
		const auto ink = phase(0.48, 1.);
		p.setClipPath(body, Qt::IntersectClip);
		p.setOpacity(ink);
		const auto shift = st::historyPreviewRevealShift * (1. - ink);
		p.translate(0., tip.y() ? shift : -shift);
		p.drawPixmap(position, snapshot);
	}
}

SettingsPreviewShadow::SettingsPreviewShadow(
	not_null<Ui::RpWidget*> owner,
	Fn<Frame()> frame)
: RpWidget(owner->parentWidget())
, _frame(std::move(frame)) {
	setAttribute(Qt::WA_TransparentForMouseEvents);
	owner->geometryValue() | rpl::on_next([=](QRect rect) {
		const auto &st = st::historySettingsPreviewShadow;
		setGeometry(rect.marginsAdded(Ui::BoxShadow::ExtendFor(st)));
	}, lifetime());
	owner->shownValue() | rpl::on_next([=](bool shown) {
		if (shown) {
			stackUnder(owner);
		}
		setVisible(shown);
	}, lifetime());
}

void SettingsPreviewShadow::paintEvent(QPaintEvent *event) {
	const auto frame = _frame();
	const auto &st = st::historySettingsPreviewShadow;
	const auto extend = Ui::BoxShadow::ExtendFor(st);
	const auto offset = QPoint(extend.left(), extend.top());
	// Images::Blur uses a fixed three-pixel radius in the mask.
	const auto ratio = 6. / st.blurRadius;
	const auto pixels = QSize(
		std::max(1, int(std::ceil(width() * ratio))),
		std::max(1, int(std::ceil(height() * ratio))));
	const auto corner = int(std::round(frame.radius * ratio));
	auto color = st::windowShadowFg->c;
	color.setAlphaF(st.opacity);
	if (_inner != frame.inner
		|| _tip != frame.tip
		|| _maskRadius != corner
		|| _color != color
		|| _mask.size() != pixels
		|| _mask.devicePixelRatio() != ratio) {
		_inner = frame.inner;
		_tip = frame.tip;
		_color = color;
		_maskRadius = corner;
		auto mask = QImage(pixels, QImage::Format_ARGB32_Premultiplied);
		mask.setDevicePixelRatio(ratio);
		mask.fill(Qt::transparent);
		{
			auto p = QPainter(&mask);
			auto hq = PainterHighQualityEnabler(p);
			p.translate(offset + st.offset);
			p.setBrush(color);
			p.setPen(Qt::NoPen);
			frame.paint(p, corner / ratio);
		}
		mask = Images::Blur(std::move(mask), true);
		_mask = Images::PixmapFast(std::move(mask));
	}
	auto p = QPainter(this);
	auto hq = PainterHighQualityEnabler(p);
	p.translate(offset);
	frame.transform(p);
	p.drawPixmap(-offset, _mask);
}

} // namespace HistoryView
