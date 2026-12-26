/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/history_view_bot_thread_button.h"

#include "data/data_changes.h"
#include "data/data_forum_topic.h"
#include "data/data_peer.h"
#include "history/view/history_view_service_message.h"
#include "history/history.h"
#include "history/history_item.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "ui/chat/chat_style.h"
#include "ui/painter.h"
#include "ui/rect.h"
#include "window/window_session_controller.h"

#include "styles/style_chat.h"

namespace HistoryView {
namespace {

[[nodiscard]] Data::ForumTopic *LastBotTopic(HistoryItem *last) {
	if (!last || !last->isRegular() || last->isService()) {
		return nullptr;
	}
	const auto peer = last->history()->peer;
	if (!peer->isForum() || !Data::IsBotCreatesTopics(peer)) {
		return nullptr;
	}
	const auto topic = last->topic();
	return (topic && !topic->isGeneral() && !topic->closed())
		? topic
		: nullptr;
}

} // namespace

void BotThreadButton::TrackLastTopic(
		not_null<History*> history,
		Fn<void()> refresh,
		rpl::lifetime &lifetime) {
	if (!history->peer->isBot()) {
		return;
	}
	history->peer->session().changes().topicUpdates(
		Data::TopicUpdate::Flag::Closed
	) | rpl::filter([=](const Data::TopicUpdate &update) {
		const auto last = history->lastMessage();
		return last && last->topic() == update.topic;
	}) | rpl::on_next(std::move(refresh), lifetime);
}

void BotThreadButton::Refresh(
		std::unique_ptr<BotThreadButton> &button,
		not_null<Ui::RpWidget*> parent,
		not_null<Window::SessionController*> controller,
		HistoryItem *last) {
	const auto topic = LastBotTopic(last);
	if (!topic) {
		button = nullptr;
	} else if (!button || button->_topic.get() != topic) {
		button = std::make_unique<BotThreadButton>(parent, controller, topic);
		topic->destroyed() | rpl::on_next([&button] {
			button = nullptr;
		}, button->lifetime());
		button->show();
	}
}

BotThreadButton::BotThreadButton(
	not_null<Ui::RpWidget*> parent,
	not_null<Window::SessionController*> controller,
	not_null<Data::ForumTopic*> topic)
: Ui::AbstractButton(parent)
, _controller(controller)
, _topic(base::make_weak(topic)) {
	setPointerCursor(true);
	setFocusPolicy(Qt::TabFocus);
	setAccessibleName(tr::lng_bot_continue_thread(tr::now));
	setClickedCallback([=] {
		const auto strong = _topic.get();
		if (strong && !strong->closed()) {
			_controller->showThread(
				strong,
				0,
				Window::SectionShow::Way::ClearStack);
		}
	});
}

int BotThreadButton::reservedHeight() const {
	return st::msgServiceMargin.top() + st::botKbButton.height;
}

void BotThreadButton::place(int width, int top, bool wide) {
	const auto outer = wide ? std::min(width, WideChatWidth()) : width;
	const auto available = outer - rect::m::sum::h(st::msgServiceMargin);
	const auto natural = st::msgServiceFont->width(accessibleName())
		+ rect::m::sum::h(st::msgServicePadding)
		+ st::topicButtonArrowSkip;
	const auto w = std::clamp(natural, 0, std::max(available, 0));
	setGeometryToLeft(
		(outer - w) / 2,
		top + st::msgServiceMargin.top(),
		w,
		st::botKbButton.height,
		width);
}

void BotThreadButton::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	auto hq = PainterHighQualityEnabler(p);
	const auto st = _controller->chatStyle();
	const auto over = isOver() || isDown() || hasFocus();
	p.setBrush(over ? st->msgServiceBgSelected() : st->msgServiceBg());
	p.setPen(Qt::NoPen);
	const auto radius = height() / 2.;
	p.drawRoundedRect(rect(), radius, radius);
	const auto left = st::msgServicePadding.left();
	const auto top = (height() - st::msgServiceFont->height) / 2;
	const auto available = width()
		- rect::m::sum::h(st::msgServicePadding)
		- st::topicButtonArrowSkip;
	if (available <= 0) {
		return;
	}
	p.setPen(st->msgServiceFg());
	p.setFont(st::msgServiceFont);
	Ui::DrawTextLeft(
		p,
		left,
		top,
		width(),
		st::msgServiceFont->elided(accessibleName(), available));
	st::topicButtonArrow.paint(
		p,
		left + available + st::topicButtonArrowPosition.x(),
		top + st::topicButtonArrowPosition.y(),
		width(),
		st->msgServiceFg()->c);
}

} // namespace HistoryView
