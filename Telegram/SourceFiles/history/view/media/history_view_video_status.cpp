/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/media/history_view_video_status.h"

#include "lang/lang_keys.h"
#include "ui/chat/chat_style.h"
#include "ui/effects/radial_animation.h"
#include "ui/cached_round_corners.h"
#include "ui/painter.h"
#include "ui/rect.h"

#include "styles/style_chat.h"
#include "styles/style_chat_style.h"

namespace HistoryView {

QRect VideoCornerDownloadRect(QPoint position) {
	const auto padding = st::msgDateImgPadding;
	const auto statusX = position.x() + st::msgDateImgDelta + padding.x();
	const auto statusY = position.y() + st::msgDateImgDelta + padding.y();
	return Rect(
		statusX + padding.y() - padding.x(),
		statusY,
		Size(st::historyVideoDownloadSize));
}

void PaintVideoCornerStatus(
		QPainter &p,
		const Ui::ChatPaintContext &context,
		const VideoCornerStatus &status) {
	const auto st = context.st;
	const auto sti = context.imageStyle();
	const auto &font = st::normalFont;
	const auto position = status.position;
	const auto outerWidth = status.outerWidth;
	const auto padding = st::msgDateImgPadding;
	const auto addLeft = status.download
		? (st::historyVideoDownloadSize + 2 * padding.y())
		: 0;
	const auto addRight = status.mute ? st::historyVideoMuteSize : 0;
	const auto downloadWidth = status.download
		? font->width(status.downloadSize)
		: 0;
	const auto statusWidth = std::max(downloadWidth, font->width(status.text))
		+ 2 * padding.x()
		+ addLeft
		+ addRight;
	const auto statusHeight = 2 * padding.y()
		+ (status.download ? st::historyVideoDownloadSize : font->height);
	const auto statusX = position.x() + st::msgDateImgDelta + padding.x();
	const auto statusY = position.y() + st::msgDateImgDelta + padding.y();
	const auto textWidth = statusWidth - 2 * padding.x();
	const auto freeHeight = statusHeight - 2 * font->height;
	const auto statusTextTop = status.download
		? (statusY + (freeHeight / 3) - padding.y())
		: statusY;
	const auto around = style::rtlrect(
		statusX - padding.x(),
		statusY - padding.y(),
		statusWidth,
		statusHeight,
		outerWidth);
	Ui::FillRoundRect(p, around, sti->msgDateImgBg, sti->msgDateImgBgCorners);
	p.setFont(font);
	p.setPen(st->msgDateImgFg());
	Ui::DrawTextLeft(
		p,
		statusX + addLeft,
		statusTextTop,
		outerWidth,
		status.text,
		textWidth);
	if (status.download) {
		const auto downloadTextTop = statusY
			+ font->height
			+ (2 * freeHeight / 3)
			- padding.y();
		Ui::DrawTextLeft(
			p,
			statusX + addLeft,
			downloadTextTop,
			outerWidth,
			status.downloadSize,
			textWidth);
		const auto inner = VideoCornerDownloadRect(position);
		const auto &icon = status.loading
			? sti->historyVideoCancel
			: sti->historyVideoDownload;
		icon.paintInCenter(p, inner);
		if (status.radial) {
			const auto line = st::historyVideoRadialLine;
			status.radial->draw(
				p,
				inner - Margins(line),
				line,
				sti->historyFileThumbRadialFg);
		}
	} else if (status.mute) {
		const auto &icon = sti->historyVideoMessageMute;
		icon.paint(
			p,
			statusX - padding.x() - padding.y() + statusWidth - addRight,
			statusY - padding.y() + (statusHeight - icon.height()) / 2,
			outerWidth);
	}
}

CompactVideoStatus ComputeCompactVideoStatus(
		QRect geometry,
		const QString &duration,
		const QString &size,
		bool download) {
	const auto delta = st::msgDateImgDelta;
	const auto padding = st::msgDateImgPadding;
	const auto height = st::normalFont->height + 2 * padding.y();
	const auto area = geometry - Margins(delta);
	const auto space = area.height() - 2 * (height + st::lineWidth);
	const auto above = (space >= height);
	const auto radialSize = above
		? std::min(space, st::historyGroupRadialSize)
		: st::historyGroupRadialSize;
	const auto available = above
		? area.width()
		: (area.width() - radialSize) / 2;
	auto width = st::msgDateFont->width(duration) + padding.x();
	if (area.height() < height || width > available) {
		return {};
	}
	const auto combined = download && (width + height <= available);
	const auto extra = combined ? height : 0;
	width += extra;
	auto text = duration;
	if (!size.isEmpty()) {
		const auto full = tr::lng_duration_and_size(
			tr::now,
			lt_duration,
			duration,
			lt_size,
			size);
		const auto fullWidth = st::msgDateFont->width(full)
			+ padding.x()
			+ extra;
		if (fullWidth <= available) {
			text = full;
			width = fullWidth;
		}
	}
	const auto outer = 2 * area.x() + area.width();
	const auto background = style::rtlrect(
		area.x(),
		area.y(),
		width,
		height,
		outer);
	const auto icon = !download || (above && !combined)
		? QRect()
		: style::rtlrect(
			area.x() + (combined ? 0 : area.width() - height),
			area.y(),
			height,
			height,
			outer);
	return { background, icon, text, radialSize };
}

void PaintCompactVideoStatus(
		QPainter &p,
		const Ui::ChatPaintContext &context,
		const CompactVideoStatus &status,
		bool loading,
		Ui::RadialAnimation *radial) {
	if (status.background.isEmpty()) {
		return;
	}
	const auto sti = context.imageStyle();
	const auto fill = [&](QRect rect) {
		Ui::FillRoundRect(
			p,
			rect,
			sti->msgDateImgBg,
			sti->msgDateImgBgCorners);
	};
	auto text = status.background;
	fill(text);
	const auto button = status.download;
	if (!button.isEmpty()) {
		if (!text.contains(button)) {
			fill(button);
		} else if (style::RightToLeft()) {
			text.setRight(button.left() - 1);
		} else {
			text.setLeft(button.right() + 1);
		}
		const auto &icon = loading
			? st::historyAudioInCancel
			: st::historyAudioInDownload;
		const auto fg = context.selected()
			? context.st->historyFileThumbIconFgSelected()
			: context.st->historyFileThumbIconFg();
		icon.paintInCenter(p, button, fg->c);
		if (radial) {
			const auto line = st::lineWidth;
			radial->draw(
				p,
				button - Margins(line),
				line,
				sti->historyFileThumbRadialFg);
		}
	}
	p.setFont(st::msgDateFont);
	p.setPen(context.st->msgDateImgFg());
	p.drawText(text, style::al_center, status.text);
}

void PaintVideoTimestampMark(
		QPainter &p,
		QRect rthumb,
		std::optional<Ui::BubbleRounding> rounding,
		crl::time position,
		crl::time duration) {
	const auto cornerRadius = [](Ui::BubbleCornerRounding corner) {
		return (corner == Ui::BubbleCornerRounding::Small)
			? Ui::BubbleRadiusSmall()
			: (corner == Ui::BubbleCornerRounding::Large)
			? Ui::BubbleRadiusLarge()
			: 0;
	};
	const auto radiusLeft = rounding
		? cornerRadius(rounding->bottomLeft)
		: st::roundRadiusSmall;
	const auto radiusRight = rounding
		? cornerRadius(rounding->bottomRight)
		: st::roundRadiusSmall;
	const auto line = st::historyVideoTimestampProgressLine;
	if (rthumb.height() <= line
		|| rthumb.width() <= radiusLeft + radiusRight
		|| position > duration) {
		return;
	}
	auto hq = PainterHighQualityEnabler(p);
	const auto used = rthumb.width() - radiusLeft - radiusRight;
	const auto progress = position / float64(duration);
	const auto edge = radiusLeft + int(base::SafeRound(used * progress));
	const auto top = rthumb.y() + rthumb.height() - line;
	const auto rest = rthumb.width() - edge;
	p.save();
	p.setPen(Qt::NoPen);
	if (edge > 0) {
		p.save();
		p.setBrush(st::windowBgActive);
		p.setClipRect(rthumb.x(), top, edge, line, Qt::IntersectClip);
		p.drawRoundedRect(
			rthumb.x(),
			top - 2 * radiusLeft,
			edge + radiusLeft,
			line + 2 * radiusLeft,
			radiusLeft,
			radiusLeft);
		p.restore();
	}
	if (rest > 0) {
		const auto left = rthumb.x() + edge;
		p.save();
		p.setBrush(st::mediaviewPlaybackProgressFg);
		p.setClipRect(left, top, rest, line, Qt::IntersectClip);
		p.drawRoundedRect(
			left - radiusRight,
			top - 2 * radiusRight,
			rest + radiusRight,
			line + 2 * radiusRight,
			radiusRight,
			radiusRight);
		p.restore();
	}
	p.restore();
}

} // namespace HistoryView
