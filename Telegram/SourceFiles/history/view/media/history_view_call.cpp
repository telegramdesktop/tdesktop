/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/media/history_view_call.h"

#include "calls/calls_instance.h"
#include "core/application.h"
#include "core/click_handler_types.h"
#include "data/data_media_types.h"
#include "history/view/history_view_cursor_state.h"
#include "history/view/history_view_element.h"
#include "history/history.h"
#include "history/history_item.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "ui/chat/chat_style.h"
#include "ui/text/format_values.h"
#include "ui/painter.h"
#include "window/window_session_controller.h"

#include "styles/style_chat.h"
#include "styles/style_chat_style.h"

namespace HistoryView {
namespace {

using State = Data::CallState;

[[nodiscard]] int ComputeDuration(State state, int duration) {
	return (state != State::Missed && state != State::Busy)
		? duration
		: 0;
}

} // namespace

Call::Call(
	not_null<Element*> parent,
	not_null<Data::Call*> call)
: Media(parent)
, _duration(ComputeDuration(call->state, call->duration))
, _state(call->state)
, _conference(call->conferenceId != 0)
, _video(call->video) {
	const auto item = parent->data();
	_text = Data::MediaCall::Text(item, _state, _conference, _video);
	_status = QLocale().toString(
		parent->dateTime().time(),
		QLocale::ShortFormat);
	if (_duration) {
		_status = tr::lng_call_duration_info(
			tr::now,
			lt_time,
			_status,
			lt_duration,
			Ui::FormatDurationWords(_duration));
	}
}

QSize Call::countOptimalSize() {
	const auto user = _parent->history()->peer->asUser();
	const auto conference = _conference;
	const auto video = _video;
	const auto contextId = _parent->data()->fullId();
	const auto id = _parent->data()->id;
	_link = std::make_shared<LambdaClickHandler>([=](ClickContext context) {
		if (conference) {
			const auto my = context.other.value<ClickHandlerContext>();
			const auto weak = my.sessionWindow;
			if (const auto strong = weak.get()) {
				QSize();
				strong->resolveConferenceCall(id, contextId);
			}
		} else if (user) {
			Core::App().calls().startOutgoingCall(user, { video });
		}
	});
	_textWidth = st::semiboldFont->width(_text);
	const auto statusWidth = st::historyCallArrowIn.width()
		+ st::historyCallStatusSkip
		+ st::normalFont->width(_status);
	const auto &icon = _video
		? st::historyCallCameraInIcon
		: _conference
		? st::historyCallGroupInIcon
		: st::historyCallInIcon;
	const auto iconSkip = st::historyCallIconSkip
		+ icon.width()
		+ st::historyCallIconPosition.x();
	auto maxWidth = std::max(
		st::historyCallWidth,
		contentLeft() + std::max(_textWidth, statusWidth) + iconSkip);
	auto minHeight = st::historyCallHeight - countTopMinus();
	if (_parent->bubbleless()) {
		minHeight -= st::historyCallTop;
	}
	return { maxWidth, minHeight };
}

void Call::draw(QPainter &p, const PaintContext &context) const {
	if (tooNarrowToPaint()) return;
	auto paintw = width();

	const auto stm = context.messageStyle();

	accumulate_min(paintw, maxWidth());

	auto nameleft = 0, nametop = 0, statustop = 0;
	auto topMinus = countTopMinus();

	nameleft = contentLeft();
	nametop = st::historyCallTop - topMinus;
	statustop = st::historyCallStatusTop - topMinus;

	const auto &icon = _video
		? stm->historyCallCameraIcon
		: _conference
		? stm->historyCallGroupIcon
		: stm->historyCallIcon;
	const auto textAvailable = paintw
		- nameleft
		- st::historyCallIconSkip
		- icon.width()
		- st::historyCallIconPosition.x();
	p.setFont(st::semiboldFont);
	p.setPen(stm->historyFileNameFg);
	Ui::DrawTextLeft(
		p,
		nameleft,
		nametop,
		paintw,
		((_textWidth > textAvailable)
			? st::semiboldFont->elided(_text, textAvailable)
			: _text));

	auto statusleft = nameleft;
	auto missed = (_state == State::Missed) || (_state == State::Busy);
	const auto &arrow = missed
		? stm->historyCallArrowMissed
		: stm->historyCallArrow;
	arrow.paint(p, statusleft + st::historyCallArrowPosition.x(), statustop + st::historyCallArrowPosition.y(), paintw);
	statusleft += arrow.width() + st::historyCallStatusSkip;

	p.setFont(st::normalFont);
	p.setPen(stm->mediaFg);
	Ui::DrawTextLeft(p, statusleft, statustop, paintw, _status);

	icon.paint(p, paintw - st::historyCallIconPosition.x() - icon.width(), st::historyCallIconPosition.y() - topMinus, paintw);
}

int Call::contentLeft() const {
	return _parent->bubbleless()
		? _parent->bubblePadding().left()
		: st::historyCallLeft;
}

int Call::countTopMinus() const {
	return _parent->bubbleless()
		? st::historyCallTop
		: isBubbleTop()
		? 0
		: st::msgFileTopMinus;
}

TextState Call::textState(QPoint point, StateRequest request) const {
	auto result = TextState(_parent);
	if (QRect(0, 0, width(), height()).contains(point)) {
		result.link = _link;
		return result;
	}
	return result;
}

} // namespace HistoryView
