/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "ui/effects/ttl_icon.h"

#include "ui/arc_angles.h"
#include "ui/painter.h"

#include "styles/style_dialogs.h"

#include <QtGui/QFontMetricsF>

namespace Ui {
namespace {

struct RingLine {
	QString text;
	QRectF ink;
};

struct RingText {
	style::font font;
	RingLine first;
	RingLine second;
};

[[nodiscard]] RingLine MeasureLine(
		const style::font &font,
		const QString &text) {
	return { text, QFontMetricsF(font->f).tightBoundingRect(text) };
}

[[nodiscard]] bool FitsCircle(QSizeF size, float64 diameter) {
	const auto w = size.width();
	const auto h = size.height();
	return (w * w + h * h) <= (diameter * diameter);
}

[[nodiscard]] QSizeF LinesSize(const RingText &text) {
	const auto &a = text.first.ink;
	if (text.second.text.isEmpty()) {
		return a.size();
	}
	const auto &b = text.second.ink;
	return {
		std::max(a.width(), b.width()),
		a.height() + st::dialogsTTLBadgeLinesSkip + b.height(),
	};
}

[[nodiscard]] QString WithoutSpaces(const QString &text) {
	auto result = QString();
	result.reserve(text.size());
	for (const auto &ch : text) {
		if (!ch.isSpace()) {
			result.append(ch);
		}
	}
	return result;
}

[[nodiscard]] std::pair<QString, QString> SplitNumber(const QString &text) {
	const auto digit = [](QChar ch) { return ch.isDigit(); };
	const auto begin = ranges::find_if(text, digit);
	if (begin == text.end()) {
		return {};
	}
	const auto end = std::find_if_not(begin, text.end(), digit);
	const auto from = int(begin - text.begin());
	const auto till = int(end - text.begin());
	auto unit = WithoutSpaces(text.mid(0, from) + text.mid(till));
	if (unit.isEmpty()) {
		return {};
	}
	return { text.mid(from, till - from), std::move(unit) };
}

[[nodiscard]] RingText FitRingText(
		const QString &text,
		const style::font &font,
		float64 diameter) {
	const auto min = std::min(
		st::dialogsTTLBadgeMinFont->size(),
		font->size());
	const auto sized = [&](int size) {
		return (size == font->size())
			? font
			: style::font(size, font->flags(), font->family());
	};
	const auto compact = WithoutSpaces(text);
	const auto variants = (compact == text)
		? std::vector<QString>{ text }
		: std::vector<QString>{ text, compact };
	auto result = RingText();
	for (auto size = font->size(); size >= min; --size) {
		const auto smaller = sized(size);
		for (const auto &variant : variants) {
			result = RingText{
				.font = smaller,
				.first = MeasureLine(smaller, variant),
			};
			if (FitsCircle(LinesSize(result), diameter)) {
				return result;
			}
		}
	}
	const auto [number, unit] = SplitNumber(text);
	if (number.isEmpty()) {
		return result;
	}
	for (auto size = font->size(); size >= min; --size) {
		const auto smaller = sized(size);
		result = RingText{
			.font = smaller,
			.first = MeasureLine(smaller, number),
			.second = MeasureLine(smaller, unit),
		};
		if (FitsCircle(LinesSize(result), diameter)) {
			break;
		}
	}
	return result;
}

} // namespace

void PaintRingText(
		QPainter &p,
		const QRectF &circle,
		const QString &text,
		const style::font &font) {
	if (text.isEmpty()) {
		return;
	}
	const auto diameter = std::min(circle.width(), circle.height());
	const auto fitted = FitRingText(text, font, diameter);
	const auto center = circle.center();
	const auto size = LinesSize(fitted);
	const auto top = center.y() - size.height() / 2.;
	const auto &first = fitted.first;
	const auto diagonal = std::hypot(size.width(), size.height());
	const auto scaled = (diagonal > diameter);
	if (scaled) {
		const auto scale = diameter / diagonal;
		p.save();
		p.translate(center);
		p.scale(scale, scale);
		p.translate(-center);
	}
	p.setFont(fitted.font);
	p.drawText(
		QPointF(
			center.x() - first.ink.center().x(),
			top - first.ink.top()),
		first.text);
	if (const auto &second = fitted.second; !second.text.isEmpty()) {
		p.drawText(
			QPointF(
				center.x() - second.ink.center().x(),
				(top
					+ first.ink.height()
					+ st::dialogsTTLBadgeLinesSkip
					- second.ink.top())),
			second.text);
	}
	if (scaled) {
		p.restore();
	}
}

void PaintTimerIcon(
		QPainter &p,
		const QRect &innerRect,
		const QString &text,
		const QColor &color) {
	constexpr auto kPenWidth = 1.5;
	const auto penWidth = style::ConvertScaleExact(kPenWidth);
	if (innerRect.width() <= 2 * penWidth) {
		return;
	}

	p.save();
	p.setPen(color);
	const auto half = penWidth / 2.;
	PaintRingText(
		p,
		QRectF(innerRect).marginsRemoved({ half, half, half, half }),
		text,
		st::dialogsScamFont);

	auto pen = QPen(color);
	pen.setJoinStyle(Qt::RoundJoin);
	pen.setCapStyle(Qt::RoundCap);
	pen.setWidthF(penWidth);

	p.setPen(pen);
	p.setBrush(Qt::NoBrush);
	p.drawArc(innerRect, arc::kQuarterLength, arc::kHalfLength);

	p.setClipRect(innerRect
		- QMargins(innerRect.width() / 2, -penWidth, -penWidth, -penWidth));
	pen.setStyle(Qt::DotLine);
	p.setPen(pen);
	p.drawEllipse(innerRect);
	p.restore();
}

} // namespace Ui
