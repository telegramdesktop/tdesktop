/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/history_view_preview_tooltip.h"

#include "ui/widgets/elastic_scroll.h"
#include "ui/painter.h"
#include "ui/rect.h"
#include "ui/ui_utility.h"

#include "styles/style_history_view_settings_preview.h"
#include "styles/style_layers.h"

#include <QtGui/QPainterPath>

namespace HistoryView {

const style::ImportantTooltip &PreviewTooltip::Style() {
	static const auto result = [] {
		auto st = st::defaultImportantTooltip;
		const auto vertical = st::historyPreviewTooltipPaddingY;
		st.bg = st::boxBg;
		st.radius = st::boxRadius;
		st.arrow = st::historyPreviewTooltipArrowSize;
		st.shift = 0;
		st.padding = QMargins(0, vertical, 0, st.radius);
		return st;
	}();
	return result;
}

PreviewTooltip::PreviewTooltip(
	not_null<Ui::ElasticScroll*> scroll,
	not_null<Ui::RpWidget*> content,
	Fn<void()> closing)
: ImportantTooltip(
	scroll,
	object_ptr<Ui::RpWidget>::fromRaw(content),
	Style())
, _content(content)
, _closing(std::move(closing))
, _shadow(std::in_place, this, [=] { return bubbleFrame(); }) {
	for (const auto child : scroll->children()) {
		const auto existing
			= dynamic_cast<PreviewTooltip*>(child);
		if (existing && existing != this) {
			existing->toggleFast(false);
		}
	}
	setHiddenCallback([=] { deleteLater(); });
	qApp->installEventFilter(this);
	auto scrolls = scroll->positionValue(
	) | rpl::skip(1) | rpl::to_empty;
	rpl::merge(
		std::move(scrolls),
		scroll->geometryChanged()
	) | rpl::take(1) | rpl::on_next([=] {
		setShownAnimated(false);
	}, lifetime());
}

bool PreviewTooltip::setAnchor(QRect anchor) {
	_anchor = anchor;
	pointAt(anchor, RectPart::Top | RectPart::Center);
	_shadow->update();
	const auto &margin = Style().margin;
	return (y() >= margin.top())
		&& (y() + height() <= parentWidget()->height() - margin.bottom());
}

void PreviewTooltip::setShownAnimated(bool shown) {
	if (_shown == shown) {
		return;
	}
	_shown = shown;
	if (!shown && _closing) {
		base::take(_closing)();
	}
	if (anim::Disabled()) {
		_growth.stop();
		_frame = {};
		toggleFast(shown);
		return;
	}
	if (_frame.isNull()) {
		toggleFast(true);
		_frame = Ui::GrabWidget(_content);
		hideChildren();
	}
	const auto from = _growth.value(shown ? 0. : 1.);
	const auto tick = [=] {
		if (!_growth.animating()) {
			_frame = {};
			if (_shown) {
				showChildren();
			} else {
				toggleFast(false);
			}
		}
		_shadow->update();
		update();
	};
	_growth.start(tick, from, shown ? 1. : 0., shown ? 120 : 110);
}

SettingsPreviewShadow::Frame PreviewTooltip::bubbleFrame() const {
	const auto center = ::rect::center(_anchor).x() - x();
	const auto &st = Style();
	const auto inner = _content->geometry().marginsAdded(st.padding);
	const auto progress = _growth.value(_shown ? 1. : 0.);
	return {
		.inner = inner,
		.tip = {
			center,
			(y() < _anchor.y()) ? height() : 0,
		},
		.arrow = st.arrow,
		.radius = std::lerp(inner.height() / 2., double(st.radius), progress),
		.progress = progress,
	};
}

void PreviewTooltip::paintEvent(QPaintEvent *) {
	const auto frame = bubbleFrame();
	auto p = QPainter(this);
	if (_frame.isNull()) {
		auto hq = PainterHighQualityEnabler(p);
		p.setBrush(Style().bg);
		p.setPen(Qt::NoPen);
		frame.paint(p, frame.radius);
	} else {
		frame.paintSnapshot(p, _frame, _content->pos());
	}
}

bool PreviewTooltip::eventFilter(QObject *watched, QEvent *event) {
	const auto type = event->type();
	const auto pressed = (type == QEvent::MouseButtonPress)
		|| (type == QEvent::MouseButtonDblClick);
	if (pressed && !isHidden()) {
		const auto chat = parentWidget()->parentWidget();
		if (const auto widget = qobject_cast<QWidget*>(watched);
			widget
			&& chat
			&& (widget == chat || chat->isAncestorOf(widget))
			&& widget != this
			&& !isAncestorOf(widget)) {
			setShownAnimated(false);
		}
	}
	return false;
}

} // namespace HistoryView
