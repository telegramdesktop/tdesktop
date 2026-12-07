/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "ui/widgets/peer_picker_cell.h"

#include "base/algorithm.h"
#include "ui/painter.h"
#include "ui/rect.h"

#include "styles/style_layers.h"
#include "styles/style_peer_picker_cell.h"

#include <QtGui/QTextLayout>

namespace Ui {

PeerPickerCell::PeerPickerCell(
	const style::PeerPickerCell &st,
	Fn<void()> update)
: _st(st)
, _check(st.item.checkbox.check, update)
, _update(std::move(update)) {
}

void PaintAvatarStackLabel(
		QPainter &p,
		const style::PeerPickerCell &st,
		QRect cell,
		int top,
		const QString &title,
		int count,
		Fn<void(int index, QRect rect)> paintAvatar) {
	const auto &item = st.item;
	p.setFont(item.nameStyle.font);
	p.setPen(item.nameFgChecked);
	const auto size = st.smallAvatar;
	Expects(count > 0);
	const auto width = cell.width() - st.columnSkip;
	const auto metrics = p.fontMetrics();
	const auto gap = st.labelGap;
	const auto step = std::clamp(
		(width - metrics.horizontalAdvance(title) - size - gap)
			/ std::max(1, count - 1),
		st.stackStepMin,
		st.stackStepMax);
	const auto icons = size + (count - 1) * step;
	const auto room = width - icons - gap;
	const auto text = metrics.elidedText(title, Qt::ElideRight, room);
	const auto total = icons + gap + metrics.horizontalAdvance(text);
	const auto x = (cell.width() - total) / 2;
	const auto mirror = [&](int left, int width) {
		return cell.x() + style::rtlrect(left, 0, width, 1, cell.width()).x();
	};
	for (auto i = 0; i < count; ++i) {
		const auto left = mirror(x + i * step, size);
		if (i) {
			p.save();
			p.setRenderHint(QPainter::Antialiasing);
			p.setPen(Qt::NoPen);
			p.setBrush(st::boxBg);
			const auto avatar = QRect(left, top, size, size);
			p.drawEllipse(avatar.adjusted(-1, -1, 1, 1));
			p.restore();
		}
		paintAvatar(i, QRect(left, top, size, size));
	}
	const auto tw = total - icons - gap;
	const auto label = QRect(mirror(x + icons + gap, tw), top, tw, size);
	p.drawText(label, Qt::AlignCenter, text);
}

void PeerPickerCell::paint(
		QPainter &p,
		QRect cell,
		bool list,
		const PeerPickerContent &content) {
	const auto &st = _st;
	const auto &item = st.item;
	const auto mirror = [&](int x, int width) {
		const auto offset = x - cell.x();
		const auto rect = style::rtlrect(offset, 0, width, 1, cell.width());
		return cell.x() + rect.x();
	};
	const auto size = list
		? st.rowAvatar
		: 2 * item.checkbox.imageRadius;
	const auto side = st.rowInset;
	const auto x = list ? cell.x() + side : rect::center(cell).x() - size / 2;
	const auto y = list
		? rect::center(cell).y() - size / 2
		: cell.y() + st.photoTop;
	const auto on = content.selected;
	if (!_initialized || _check.checked() != on) {
		const auto animate = _initialized;
		_initialized = true;
		_check.setDisplayInactive(list);
		const auto type = animate ? anim::type::normal : anim::type::instant;
		_check.setChecked(on, type);
		if (animate && !list) {
			_scale.start(
				_update,
				_scale.value(on ? 0. : 1.),
				on ? 1. : 0.,
				on ? 200 : 400,
				anim::easeOutBack);
		}
	}
	const auto ratio = list ? 0. : _scale.value(on ? 1. : 0.);
	const auto avatar = QRect(mirror(x, size), y, size, size);
	if (ratio > 0.) {
		p.save();
		p.setRenderHint(QPainter::Antialiasing);
		p.setOpacity(p.opacity() * std::min(1., ratio));
		p.setBrush(Qt::NoBrush);
		const auto line = st::lineWidth * 2;
		p.setPen(QPen(item.nameFgChecked->c, line));
		const auto half = line / 2.;
		const auto border = QMarginsF(half, half, half, half);
		const auto outline = QRectF(avatar).marginsRemoved(border);
		const auto rounded = content.rounded;
		const auto radius = rounded ? size / 4. : size / 2.;
		p.drawRoundedRect(outline, radius, radius);
		p.restore();
	}
	const auto inset = int(base::SafeRound(size * ratio / 15.));
	content.paintAvatar(p, avatar.adjusted(inset, inset, -inset, -inset));
	const auto &check = item.checkbox.check;
	const auto checkLeft = cell.x() + cell.width() - side - check.size;
	auto badge = list
		? QPoint(checkLeft, rect::center(cell).y() - check.size / 2)
		: QPoint(x + size - check.size, y + size - check.size);
	badge.setX(mirror(badge.x(), check.size));
	if (list && !on && content.opensPage) {
		p.setPen(item.statusFg);
		const auto rect = QRect(badge, QSize(check.size, check.size));
		const auto arrow = style::RightToLeft() ? u"‹"_q : u"›"_q;
		p.drawText(rect, Qt::AlignCenter, arrow);
	} else {
		_check.paint(p, badge.x(), badge.y(), cell.width());
	}
	const auto &title = content.title;
	p.setPen(on ? item.nameFgChecked : item.nameFg);
	p.setFont(item.nameStyle.font);
	if (!list) {
		const auto label = cell.adjusted(
			st.columnSkip / 2,
			st.photoTop + size + st.nameTop,
			-st.columnSkip / 2,
			0);
		if (content.paintTitleIcon) {
			const auto small = st.smallAvatar;
			const auto gap = st.labelGap;
			const auto room = label.width() - small - gap;
			const auto metrics = p.fontMetrics();
			const auto text = metrics.elidedText(title, Qt::ElideRight, room);
			const auto tw = p.fontMetrics().horizontalAdvance(text);
			const auto block = small + gap + tw;
			const auto left = rect::center(label).x() - block / 2;
			const auto icon = QRect(left, label.top(), small, small);
			content.paintTitleIcon(p, icon);
			const auto textRect = QRect(
				left + small + gap,
				label.top(),
				tw,
				label.height());
			p.drawText(textRect, Qt::AlignTop, text);
		} else {
			const auto align = Qt::AlignHCenter | Qt::AlignTop;
			p.drawText(label, align | Qt::TextWordWrap, title);
		}
		return;
	}
	const auto left = x + size + side;
	const auto width = checkLeft - side - left;
	const auto status = !content.subtitle.isEmpty();
	const auto h = p.fontMetrics().height();
	const auto top = rect::center(cell).y() - (status ? h : h / 2);
	const auto metrics = p.fontMetrics();
	const auto text = metrics.elidedText(title, Qt::ElideRight, width);
	const auto align = style::RightToLeft() ? Qt::AlignRight : Qt::AlignLeft;
	const auto label = QRect(mirror(left, width), top, width, h);
	p.drawText(label, align, text);
	if (status) {
		p.setPen(item.statusFg);
		p.setFont(st::normalFont);
		p.drawText(label.translated(0, h), align, content.subtitle);
	}
}

void PaintPickerTile(
		QPainter &p,
		const style::PeerPickerCell &st,
		QRect cell,
		const QString &text,
		bool active,
		Fn<void(QRect)> paintIcon) {
	const auto &item = st.item;
	const auto size = 2 * item.checkbox.imageRadius;
	const auto left = rect::center(cell).x() - size / 2;
	paintIcon(QRect(left, cell.y() + st.photoTop, size, size));
	p.setPen(active ? item.nameFgChecked : item.nameFg);
	p.setFont(item.nameStyle.font);
	const auto label = cell.adjusted(
		st.columnSkip / 2,
		st.photoTop + size + st.nameTop,
		-st.columnSkip / 2,
		0);
	const auto metrics = p.fontMetrics();
	auto layout = QTextLayout(text, p.font());
	layout.beginLayout();
	auto line = layout.createLine();
	if (line.isValid()) {
		line.setLineWidth(label.width());
		const auto split = line.textLength();
		p.drawText(
			label,
			Qt::AlignHCenter | Qt::AlignTop,
			metrics.elidedText(
				text.left(split).trimmed(),
				Qt::ElideRight,
				label.width()));
		p.drawText(
			label.translated(0, metrics.height()),
			Qt::AlignHCenter | Qt::AlignTop,
			metrics.elidedText(
				text.mid(split).trimmed(),
				Qt::ElideRight,
				label.width()));
	}
	layout.endLayout();
}

} // namespace Ui
