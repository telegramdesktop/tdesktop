/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "ui/chat/chat_reaction_background.h"

#include "ui/chat/chat_style.h"
#include "ui/painter.h"

#include <QtGui/QPaintEngine>
#include <QtGui/QPainterPath>

#include <cmath>

namespace Ui {
namespace {

const ReactionBackgroundCache::Entry &LookupBackground(
		ReactionBackgroundCache &cache,
		const QColor &color,
		int height,
		int ratio,
		qreal opacity) {
	for (const auto &entry : cache.entries) {
		if (entry.height == height
			&& entry.ratio == ratio
			&& entry.color == color
			&& entry.opacity == opacity) {
			return entry;
		}
	}
	auto &entry = cache.entries[cache.next];
	cache.next = (cache.next + 1) % cache.entries.size();
	const auto cap = (height + 1) / 2;
	const auto size = QSize(2 * cap + 2, height);
	entry.color = color;
	entry.height = height;
	entry.ratio = ratio;
	entry.opacity = opacity;
	entry.caps = QImage(size * ratio, QImage::Format_ARGB32_Premultiplied);
	entry.caps.setDevicePixelRatio(ratio);
	entry.caps.fill(Qt::transparent);
	{
		auto p = QPainter(&entry.caps);
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		p.setBrush(color);
		p.setOpacity(opacity);
		p.drawRoundedRect(QRect(QPoint(), size), height / 2., height / 2.);
	}
	entry.middle = entry.caps.pixelColor(cap * ratio, height * ratio / 2);
	return entry;
}

} // namespace

void ChatStyle::paintReactionBackground(
		QPainter &p,
		QRect rect,
		const QColor &color) const {
	const auto height = rect.height();
	const auto cap = (height + 1) / 2;
	const auto ratio = p.device()->devicePixelRatioF();
	const auto &matrix = p.deviceTransform();
	const auto engine = p.paintEngine();
	const auto device = engine->paintDevice();
	const auto format = (engine->type() == QPaintEngine::Raster
		&& device->devType() == QInternal::Image)
		? static_cast<const QImage*>(device)->format()
		: QImage::Format_Invalid;
	p.setBrush(color);
	if (height <= 0
		|| rect.width() < 2 * cap
		|| (format != QImage::Format_RGB32
			&& format != QImage::Format_ARGB32_Premultiplied)
		|| p.compositionMode() != QPainter::CompositionMode_SourceOver
		|| ratio != int(ratio)
		|| matrix.type() > QTransform::TxScale
		|| matrix.m11() != ratio
		|| matrix.m22() != ratio
		|| matrix.dx() != std::trunc(matrix.dx())
		|| matrix.dy() != std::trunc(matrix.dy())
		|| (p.hasClipping()
			&& !p.clipPath().contains(
				QRectF(rect).adjusted(-1., -1., 1., 1.)))) {
		p.drawRoundedRect(rect, height / 2., height / 2.);
		return;
	}
	const auto opacity = p.opacity();
	if (!_reactionBackground) {
		_reactionBackground = std::make_unique<ReactionBackgroundCache>();
	}
	const auto &entry = LookupBackground(
		*_reactionBackground,
		color,
		height,
		int(ratio),
		opacity);
	const auto left = QRect(rect.topLeft(), QSize(cap, height));
	const auto right = left.translated(rect.width() - cap, 0);
	const auto source = QRect(QPoint(), left.size() * entry.ratio);
	p.setOpacity(1.);
	p.drawImage(left, entry.caps, source);
	if (rect.width() > 2 * cap) {
		p.fillRect(rect.adjusted(cap, 0, -cap, 0), entry.middle);
	}
	p.drawImage(
		right,
		entry.caps,
		source.translated(entry.caps.width() - source.width(), 0));
	p.setOpacity(opacity);
}

} // namespace Ui
