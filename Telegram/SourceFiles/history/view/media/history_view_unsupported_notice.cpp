/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/media/history_view_unsupported_notice.h"

#include "core/update_checker.h"
#include "history/view/history_view_cursor_state.h"
#include "history/view/history_view_element.h"
#include "lang/lang_keys.h"

#include "styles/style_chat.h"

#include <QtGui/QPainter>

namespace HistoryView {
namespace {

[[nodiscard]] ClickHandlerPtr MakeUpdateTelegramHandler() {
	return std::make_shared<LambdaClickHandler>([] {
		Core::UpdateApplication();
	});
}

} // namespace

UnsupportedNotice::UnsupportedNotice(not_null<Element*> parent)
: Media(parent)
, _link(MakeUpdateTelegramHandler()) {
	_card.setTexts(
		tr::lng_unsupported_message_title(tr::now),
		tr::lng_unsupported_message_text(tr::now),
		tr::lng_unsupported_message_update(tr::now));
}

QSize UnsupportedNotice::countOptimalSize() {
	const auto margins = cardMargins();
	const auto height = _card.resizeGetHeight(st::unsupportedNoticeMaxWidth);
	return {
		margins.left() + _card.width() + margins.right(),
		margins.top() + height + margins.bottom(),
	};
}

QSize UnsupportedNotice::countCurrentSize(int newWidth) {
	const auto margins = cardMargins();
	accumulate_min(newWidth, maxWidth());
	const auto available = std::max(
		newWidth - margins.left() - margins.right(),
		0);
	const auto height = _card.resizeGetHeight(available);
	return {
		margins.left() + _card.width() + margins.right(),
		margins.top() + height + margins.bottom(),
	};
}

void UnsupportedNotice::draw(QPainter &p, const PaintContext &context) const {
	const auto margins = cardMargins();
	const auto card = QRect(
		margins.left(),
		margins.top(),
		_card.width(),
		_card.height());
	if (_parent->bubbleless()) {
		_card.paintInBubble(p, context, card, _ripple.get());
	} else {
		_card.paint(p, context, card, _ripple.get());
	}
}

TextState UnsupportedNotice::textState(
		QPoint point,
		StateRequest request) const {
	auto result = TextState(_parent);
	const auto button = buttonRect();
	if (button.contains(point)) {
		result.link = _link;
		_lastPoint = point - button.topLeft();
	}
	return result;
}

bool UnsupportedNotice::toggleSelectionByHandlerClick(
		const ClickHandlerPtr &p) const {
	return true;
}

bool UnsupportedNotice::dragItemByHandler(const ClickHandlerPtr &p) const {
	return true;
}

void UnsupportedNotice::clickHandlerPressedChanged(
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

bool UnsupportedNotice::needsBubble() const {
	return false;
}

bool UnsupportedNotice::customInfoLayout() const {
	return true;
}

QMargins UnsupportedNotice::cardMargins() const {
	return _parent->bubbleless()
		? _parent->bubblePadding()
		: st::msgServiceMargin;
}

QRect UnsupportedNotice::buttonRect() const {
	const auto margins = cardMargins();
	return _card.buttonRect().translated(margins.left(), margins.top());
}

} // namespace HistoryView
