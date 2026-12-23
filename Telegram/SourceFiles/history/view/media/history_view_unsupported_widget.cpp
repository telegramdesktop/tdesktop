/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/media/history_view_unsupported_widget.h"

#include "core/update_checker.h"
#include "history/view/history_view_cursor_state.h"
#include "history/view/history_view_element.h"
#include "lang/lang_keys.h"
#include "ui/rect.h"

#include "styles/style_chat.h"

#include <QtGui/QPainter>

namespace HistoryView {

UnsupportedWidget::UnsupportedWidget(not_null<Element*> parent)
: Media(parent)
, _link(std::make_shared<LambdaClickHandler>([] {
	Core::UpdateApplication();
})) {
	_card.setTexts(
		tr::lng_unsupported_message_title(tr::now),
		tr::lng_unsupported_message_text(tr::now),
		tr::lng_unsupported_message_update(tr::now));
}

UnsupportedWidget::~UnsupportedWidget() = default;

QSize UnsupportedWidget::countOptimalSize() {
	const auto padding = inBubblePadding();
	const auto height = _card.resizeGetHeight(st::unsupportedNoticeMaxWidth);
	return {
		rect::m::sum::h(padding) + _card.width(),
		rect::m::sum::v(padding) + height,
	};
}

QSize UnsupportedWidget::countCurrentSize(int newWidth) {
	const auto padding = inBubblePadding();
	const auto available = std::max(newWidth - rect::m::sum::h(padding), 0);
	const auto height = _card.resizeGetHeight(available);
	return { newWidth, rect::m::sum::v(padding) + height };
}

void UnsupportedWidget::draw(QPainter &p, const PaintContext &context) const {
	_card.paintInBubble(p, context, cardRect(), _ripple.get());
}

TextState UnsupportedWidget::textState(
		QPoint point,
		StateRequest request) const {
	auto result = TextState(_parent);
	const auto button = _card.buttonRect().translated(cardRect().topLeft());
	if (button.contains(point)) {
		result.link = _link;
		_lastPoint = point - button.topLeft();
	}
	return result;
}

bool UnsupportedWidget::toggleSelectionByHandlerClick(
		const ClickHandlerPtr &p) const {
	return true;
}

bool UnsupportedWidget::dragItemByHandler(const ClickHandlerPtr &p) const {
	return true;
}

void UnsupportedWidget::clickHandlerPressedChanged(
		const ClickHandlerPtr &handler,
		bool pressed) {
	if (handler == _link) {
		_card.buttonPressedChanged(
			_ripple,
			pressed,
			_lastPoint,
			[=] { repaint(); });
	}
}

bool UnsupportedWidget::hideMessageText() const {
	return false;
}

bool UnsupportedWidget::needsBubble() const {
	return true;
}

bool UnsupportedWidget::customInfoLayout() const {
	return false;
}

QMargins UnsupportedWidget::inBubblePadding() const {
	if (_parent->bubbleless()) {
		return _parent->bubblePadding();
	}
	const auto info = _parent->hidesBottomInfo()
		? 0
		: (st::mediaInBubbleSkip + _parent->skipBlockHeight());
	return {
		st::msgPadding.left(),
		isBubbleTop() ? st::msgPadding.left() : 0,
		st::msgPadding.right(),
		isBubbleBottom() ? (st::msgPadding.bottom() + info) : 0,
	};
}

QRect UnsupportedWidget::cardRect() const {
	const auto padding = inBubblePadding();
	return QRect(
		padding.left(),
		padding.top(),
		_card.width(),
		_card.height());
}

} // namespace HistoryView
