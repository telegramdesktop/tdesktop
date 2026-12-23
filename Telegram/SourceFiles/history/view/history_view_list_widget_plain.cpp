/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/history_view_list_widget.h"

#include "core/application.h"
#include "core/core_settings.h"
#include "history/view/history_view_about_view.h"
#include "history/view/history_view_bottom_info.h"
#include "history/view/history_view_cursor_state.h"
#include "history/view/history_view_element.h"
#include "history/view/history_view_reply_button.h"
#include "history/view/reactions/history_view_reactions_button.h"
#include "history/history_item.h"
#include "ui/chat/chat_style.h"
#include "ui/chat/chat_theme.h"
#include "ui/chat/chat_theme_readability.h"
#include "ui/widgets/shadow.h"
#include "ui/rect.h"
#include "ui/ui_utility.h"
#include "window/section_widget.h"
#include "window/window_adaptive.h"
#include "window/window_session_controller.h"

#include "styles/style_basic.h"
#include "styles/style_chat.h"

namespace HistoryView {
namespace {

constexpr auto kPlainRunBreakMinutes = 2;
constexpr auto kPlainRunLimitMinutes = 5;

} // namespace

rpl::producer<bool> WindowListDelegate::listBubblelessIncomingValue() {
	switch (listContext()) {
	case Context::History:
	case Context::Replies:
	case Context::Pinned:
	case Context::Monoforum:
	case Context::SavedSublist:
	case Context::ScheduledTopic:
		return Core::App().settings().plainModeValue();
	default:
		return ListDelegate::listBubblelessIncomingValue();
	}
}

void WindowListDelegate::applyChatStyle(
		const std::shared_ptr<Ui::ChatTheme> &theme) {
	_chatStyleApplied = true;
	_window->setChatStyleTheme(
		theme,
		(Core::App().settings().plainMode()
			? Ui::ChatSurface::Page
			: Ui::ChatSurface::Wallpaper));
}

void WindowListDelegate::refreshChatStyle(
		const std::shared_ptr<Ui::ChatTheme> &theme) {
	if (_chatStyleApplied) {
		applyChatStyle(theme);
	}
}

QPixmap WindowListDelegate::grabWithChatStyle(
		not_null<Window::SectionWidget*> section,
		const std::shared_ptr<Ui::ChatTheme> &theme) {
	const auto installedTheme = _chatStyleApplied
		? _window->chatStyleTheme()
		: nullptr;
	const auto installedSurface = _window->chatStyle()->surface();
	applyChatStyle(theme);
	auto result = Ui::GrabWidget(section);
	if (installedTheme) {
		_window->setChatStyleTheme(installedTheme, installedSurface);
	}
	return result;
}

void WindowListDelegate::paintChatBackground(
		not_null<Window::SectionWidget*> section,
		not_null<Ui::ChatTheme*> theme,
		QRect clip) const {
	const auto st = _window->chatStyle();
	if (st->surface() == Ui::ChatSurface::Page) {
		QPainter(section).fillRect(clip, Ui::PageSurfaceColor(*st));
	} else {
		Window::SectionWidget::PaintBackground(_window, theme, section, clip);
	}
}

void WindowListDelegate::updateBottomShadow(
		base::unique_qptr<Ui::PlainShadow> &shadow,
		not_null<Window::SectionWidget*> section,
		QRect scroll) const {
	if (!Core::App().settings().plainMode()) {
		shadow = nullptr;
		return;
	} else if (!shadow) {
		shadow = base::make_unique_q<Ui::PlainShadow>(section);
		if (!section->animatingShow()) {
			shadow->show();
		}
	}
	const auto left = std::max(
		scroll.x(),
		_window->adaptive().isOneColumn() ? 0 : st::lineWidth);
	shadow->setGeometry(
		left,
		rect::bottom(scroll) - st::lineWidth,
		rect::right(scroll) - left,
		st::lineWidth);
}

bool ListWidget::elementBubblelessIncoming() {
	return _bubblelessIncoming;
}

void ListWidget::applyBubblelessIncoming() {
	for (const auto views : { &_views, &_viewsCapacity }) {
		for (const auto &[item, view] : *views) {
			if (const auto raw = view.get()) {
				raw->refreshBubbleless();
				raw->setPendingResize();
			}
		}
	}
	if (const auto about = aboutView(); about && about->view()) {
		about->view()->setPendingResize();
	}
	if (_reactionsManager) {
		_reactionsManager->updateButton({});
	}
	if (_replyButtonManager) {
		_replyButtonManager->updateButton({});
	}
	markReadMetricsStale();
	updateItemsGeometry();
	update();
	mouseActionUpdate();
}

int ListWidget::refreshPlainRunStart(int index) {
	auto result = -1;
	for (auto i = index; i != 0;) {
		const auto view = _items[--i].get();
		if (!view->isHidden()) {
			result = i;
			if (!view->isAttachedToPrevious()) {
				break;
			}
		}
	}
	return (result >= 0) ? result : refreshFirstShown();
}

ListWidget::PlainRun ListWidget::startPlainRun(
		not_null<const Element*> view) const {
	const auto minute = _bubblelessIncoming
		? BottomInfoMinuteFromView(view)
		: 0;
	return { .startMinute = minute, .lastMinute = minute };
}

bool ListWidget::continuePlainRun(
		PlainRun &run,
		not_null<const Element*> previous,
		not_null<const Element*> next,
		bool attached) const {
	if (!_bubblelessIncoming) {
		return attached;
	}
	const auto out = next->hasOutLayout();
	const auto minute = BottomInfoMinuteFromView(next);
	const auto inTime = !next->data()->isPost()
		&& (std::abs(minute - run.lastMinute) < kPlainRunBreakMinutes)
		&& (std::abs(minute - run.startMinute) < kPlainRunLimitMinutes);
	const auto result = attached
		&& (previous->hasOutLayout() == out)
		&& (out
			|| (inTime
				&& !previous->hasPlainReply()
				&& !next->hasPlainReply()));
	if (!result) {
		run.startMinute = minute;
	}
	run.lastMinute = minute;
	run.mayMove = result || next->isAttachedToPrevious();
	return result;
}

ListWidget::RowTextState ListWidget::stateUnderReactionButton(
		QPoint point,
		not_null<Reactions::ButtonParameters*> parameters) const {
	auto result = RowTextState();
	if (!_bubblelessIncoming
		|| !_useCornerReaction
		|| _reactionsManager->overExpandedButton(point)) {
		return result;
	}
	const auto view = strictFindItemByY(point.y());
	result.view = view;
	if (!view || !view->bubbleless()) {
		return result;
	}
	const auto itemPoint = mapPointToItem(point, view);
	*parameters = reactionButtonParameters(view, itemPoint, TextState());
	auto button = QRect(QPoint(), st::reactionCornerSize);
	button.moveCenter(parameters->center);
	if (parameters->context && button.contains(parameters->pointer)) {
		result.request = rowTextStateRequest();
		result.state = view->textState(itemPoint, *result.request);
	}
	return result;
}

} // namespace HistoryView
