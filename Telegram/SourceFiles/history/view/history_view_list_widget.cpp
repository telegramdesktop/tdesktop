/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/history_view_list_widget.h"

#include "api/api_views.h"
#include "api/api_who_reacted.h"
#include "apiwrap.h"
#include "base/qt/qt_key_modifiers.h"
#include "base/unixtime.h"
#include "boxes/delete_messages_box.h"
#include "boxes/moderate_messages_box.h"
#include "boxes/premium_preview_box.h"
#include "boxes/send_gif_with_caption_box.h"
#include "chat_helpers/emoji_interactions.h"
#include "chat_helpers/message_field.h"
#include "chat_helpers/stickers_emoji_pack.h"
#include "core/application.h"
#include "core/click_handler_types.h"
#include "core/core_settings.h"
#include "core/phone_click_handler.h"
#include "core/shortcuts.h"
#include "data/components/sponsored_messages.h"
#include "data/data_changes.h"
#include "data/data_channel.h"
#include "data/data_chat.h"
#include "data/data_document.h"
#include "data/data_file_click_handler.h"
#include "data/data_folder.h"
#include "data/data_histories.h"
#include "data/data_media_types.h"
#include "data/data_message_reactions.h"
#include "data/data_peer.h"
#include "data/data_peer_values.h"
#include "data/data_photo.h"
#include "data/data_poll.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "dialogs/ui/dialogs_video_userpic.h"
#include "history/view/media/history_view_gram_transfer.h"
#include "history/view/media/history_view_media.h"
#include "history/view/media/history_view_sticker.h"
#include "history/view/reactions/history_view_reactions.h"
#include "history/view/reactions/history_view_reactions_button.h"
#include "history/view/reactions/history_view_reactions_selector_keyboard.h"
#include "history/view/history_view_about_view.h"
#include "history/view/history_view_add_poll_option.h"
#include "history/view/history_view_bot_thread_button.h"
#include "history/view/history_view_context_menu.h"
#include "history/view/history_view_copy_selection.h"
#include "history/view/history_view_cursor_state.h"
#include "history/view/history_view_drag.h"
#include "history/view/history_view_element.h"
#include "history/view/history_view_element_overlay.h"
#include "history/view/history_view_emoji_interactions.h"
#include "history/view/history_view_message.h"
#include "history/view/history_view_quick_action.h"
#include "history/view/history_view_reaction_preview.h"
#include "history/view/history_view_read_metrics_tracker.h"
#include "history/view/history_view_reply_button.h"
#include "history/view/history_view_selection_modifier.h"
#include "history/view/history_view_service_message.h"
#include "history/view/history_view_top_peers_selector.h"
#include "history/view/history_view_touch_speed.h"
#include "history/view/history_view_translate_tracker.h"
#include "history/history.h"
#include "history/history_item.h"
#include "history/history_item_components.h"
#include "history/history_item_helpers.h"
#include "history/history_item_text.h"
#include "history/history_streamed_drafts.h"
#include "lang/lang_keys.h"
#include "lang/lang_tag.h"
#include "layout/layout_selection.h"
#include "main/main_session.h"
#include "mainwidget.h"
#include "mainwindow.h"
#include "media/player/media_player_instance.h"
#include "payments/payments_reaction_process.h"
#include "secret_chats/secret_chats_file_access.h"
#include "tgw/tgw_scroll.h"
#include "tgw/tgw_selection.h"
#include "tgw/tgw_touch.h"
#include "ui/chat/chat_style.h"
#include "ui/chat/chat_theme.h"
#include "ui/effects/message_sending_animation_controller.h"
#include "ui/effects/path_shift_gradient.h"
#include "ui/effects/reaction_fly_animation.h"
#include "ui/layers/generic_box.h"
#include "ui/widgets/menu/menu_add_action_callback_factory.h"
#include "ui/widgets/elastic_scroll.h"
#include "ui/widgets/popup_menu.h"
#include "ui/widgets/scroll_area.h"
#include "ui/inactive_press.h"
#include "ui/power_saving.h"
#include "ui/rect.h"
#include "ui/screen_reader_mode.h"
#include "ui/ui_utility.h"
#include "window/section_widget.h"
#include "window/window_adaptive.h"
#include "window/window_peer_menu.h"
#include "window/window_session_controller.h"

#include <QtCore/QMimeData>
#include <QtWidgets/QApplication>

#include "styles/style_chat.h"

#include <QtGui/QPainter>

namespace HistoryView {
namespace {

constexpr auto kPreloadedScreensCount = 4;
constexpr auto kPreloadIfLessThanScreens = 2;
constexpr auto kPreloadedScreensCountFull
	= kPreloadedScreensCount + 1 + kPreloadedScreensCount;
constexpr auto kClearUserpicsAfter = 50;
constexpr auto kScrollDateHideOnDayCrossingTimeout = crl::time(3000);
constexpr auto kSendingLandingArmTimeout = crl::time(1000);
constexpr auto kSendingLandingSettleTimeout = crl::time(600);
constexpr auto kSendingLandingCheckDelay = crl::time(100);

[[nodiscard]] std::unique_ptr<TranslateTracker> MaybeTranslateTracker(
		History *history) {
	return history ? std::make_unique<TranslateTracker>(history) : nullptr;
}

[[nodiscard]] std::unique_ptr<ReadMetricsTracker> MaybeReadMetricsTracker(
		Context context,
		History *history,
		not_null<ListDelegate*> delegate) {
	if (!history
		|| (context != Context::History && context != Context::Replies)) {
		return nullptr;
	}
	auto result = std::make_unique<ReadMetricsTracker>(
		&history->session(),
		[=](not_null<HistoryItem*> item) {
			return delegate->listReadMetricTag(item);
		});
	result->registerActivity(); // Opening counts.
	return result;
}

[[nodiscard]] bool HidesDates(Context context) {
	return (context == Context::ShortcutMessages)
		|| (context == Context::WelcomeMessages);
}

[[nodiscard]] bool HasWithheldInlineKeyboard(not_null<HistoryItem*> item) {
	if (!item->hideInlineKeyboard()) {
		return false;
	}
	const auto markup = item->inlineReplyMarkup();
	return !markup->data.rows.empty()
		&& !markup->inlineKeyboard
		&& !markup->hiddenBy(item->media());
}

} // namespace

struct ListWidget::FirstContentHold final : base::has_weak_ptr {
	std::optional<Data::MessagesSlice> slice;
	base::flat_set<not_null<PeerData*>> watched;
	base::Timer timer;
	rpl::lifetime lifetime;
	uint64 generation = 0;
	bool releasePending = false;
};

Api::ReadMetricTag ListDelegate::listReadMetricTag(
		not_null<HistoryItem*> item) {
	return { .surface = ChatReadSurface(item->history()->peer) };
}

bool ListDelegate::listElementCanReadTill(not_null<const Element*> view) {
	return view->data()->isRegular();
}

WindowListDelegate::WindowListDelegate(
	not_null<Window::SessionController*> window,
	PlainMode plainMode)
: _window(window)
, _plainMode(plainMode) {
}

not_null<Window::SessionController*> WindowListDelegate::listWindow() {
	return _window;
}

not_null<QWidget*> WindowListDelegate::listEmojiInteractionsParent() {
	return _window->content();
}

not_null<const Ui::ChatStyle*> WindowListDelegate::listChatStyle() {
	return _window->chatStyle();
}

rpl::producer<bool> WindowListDelegate::listChatWideValue() {
	return _window->adaptive().chatWideValue();
}

auto WindowListDelegate::listMakeReactionsManager(
	QWidget *wheelEventsTarget,
	Fn<void(QRect)> update)
-> std::unique_ptr<Reactions::Manager> {
	return std::make_unique<Reactions::Manager>(
		wheelEventsTarget,
		std::move(update));
}

void WindowListDelegate::listVisibleAreaUpdated() {
	_window->floatPlayerAreaUpdated();
}

std::shared_ptr<Ui::Show> WindowListDelegate::listUiShow() {
	return _window->uiShow();
}

void WindowListDelegate::listShowPollResults(
		not_null<PollData*> poll,
		FullMsgId context) {
	_window->showPollResults(poll, context);
}

void WindowListDelegate::listCancelUploadLayer(not_null<HistoryItem*> item) {
	_window->cancelUploadLayer(item);
}

bool WindowListDelegate::listAnimationsPaused() {
	return _window->isGifPausedAtLeastFor(Window::GifPauseReason::Any);
}

auto WindowListDelegate::listSendingAnimation()
-> Ui::MessageSendingAnimationController * {
	return &_window->sendingAnimation();
}

Ui::ChatPaintContext WindowListDelegate::listPreparePaintContext(
		Ui::ChatPaintContextArgs &&args) {
	return _window->preparePaintContext(std::move(args), listChatStyle());
}

bool WindowListDelegate::listMarkingContentRead() {
	return _window->widget()->markingAsRead();
}

bool WindowListDelegate::listIgnorePaintEvent(QWidget *w, QPaintEvent *e) {
	return _window->contentOverlapped(w, e);
}

bool WindowListDelegate::listShowReactPremiumError(
		not_null<HistoryItem*> item,
		const Data::ReactionId &id) {
	return Window::ShowReactPremiumError(_window, item, id);
}

auto WindowListDelegate::listFillSenderUserpicMenu(PeerId userpicPeerId)
-> base::unique_qptr<Ui::PopupMenu> {
	return nullptr;
}

void WindowListDelegate::listWindowSetInnerFocus() {
	_window->widget()->setInnerFocus();
}

bool WindowListDelegate::listAllowsDragForward() {
	return _window->adaptive().isOneColumn();
}

void WindowListDelegate::listLaunchDrag(
		std::unique_ptr<QMimeData> data,
		Fn<void()> finished) {
	_window->widget()->launchDrag(std::move(data), std::move(finished));
}

ListWidget::MouseState::MouseState() : pointState(PointState::Outside) {
}

ListWidget::MouseState::MouseState(
	FullMsgId itemId,
	int height,
	QPoint point,
	PointState pointState)
: itemId(itemId)
, height(height)
, point(point)
, pointState(pointState) {
}

template <ListWidget::EnumItemsDirection direction, typename Method>
void ListWidget::enumerateItems(Method method) {
	constexpr auto TopToBottom = (direction == EnumItemsDirection::TopToBottom);

	// No displayed messages in this history.
	if (_items.empty()) {
		return;
	}
	if (_visibleBottom <= _itemsTop || _itemsTop + _itemsHeight <= _visibleTop) {
		return;
	}

	auto collapseGapTotal = 0;
	for (const auto &gap : collapseGaps()) {
		collapseGapTotal += gap.height;
	}

	const auto beginning = begin(_items);
	const auto ending = end(_items);
	auto from = TopToBottom
		? std::lower_bound(
			beginning,
			ending,
			_visibleTop - collapseGapTotal,
			[this](auto &elem, int top) {
				return this->itemTop(elem) + elem->height() <= top;
			})
		: std::upper_bound(
			beginning,
			ending,
			_visibleBottom,
			[this](int bottom, auto &elem) {
				return this->itemTop(elem) + elem->height() >= bottom;
			});
	auto wasEnd = (from == ending);
	if (wasEnd) {
		--from;
	}

	const auto gapCount = int(collapseGaps().size());
	auto nextGapIndex = 0;
	auto collapseShift = 0;
	if (TopToBottom) {
		const auto firstTop = itemTop(from->get());
		for (; nextGapIndex < gapCount; ++nextGapIndex) {
			if (firstTop < collapseGaps()[nextGapIndex].absY) break;
			collapseShift += collapseGaps()[nextGapIndex].height;
		}
	} else {
		collapseShift = collapseGapTotal;
		nextGapIndex = gapCount;
	}

	while (true) {
		auto view = from->get();
		auto logicalTop = itemTop(view);

		if (TopToBottom) {
			while (nextGapIndex < gapCount) {
				const auto &gap = collapseGaps()[nextGapIndex];
				if (logicalTop < gap.absY) break;
				collapseShift += gap.height;
				++nextGapIndex;
			}
		} else {
			while (nextGapIndex > 0) {
				const auto &gap = collapseGaps()[nextGapIndex - 1];
				if (logicalTop >= gap.absY) break;
				collapseShift -= gap.height;
				--nextGapIndex;
			}
		}

		auto itemtop = logicalTop + collapseShift;
		auto itembottom = itemtop + view->height();

		if (TopToBottom) {
			if (itembottom <= _visibleTop) {
				if (++from == ending) {
					break;
				}
				continue;
			}
		} else {
			if (itemtop >= _visibleBottom) {
				if (from == beginning) {
					break;
				}
				--from;
				continue;
			}
		}

		if (!method(view, itemtop, itembottom)) {
			return;
		}

		// Skip all the items that are below / above the visible area.
		if (TopToBottom) {
			if (itembottom >= _visibleBottom) {
				return;
			}
		} else {
			if (itemtop <= _visibleTop) {
				return;
			}
		}

		if (TopToBottom) {
			if (++from == ending) {
				break;
			}
		} else {
			if (from == beginning) {
				break;
			}
			--from;
		}
	}
}

template <typename Method>
void ListWidget::enumerateUserpics(Method method) {
	// Find and remember the top of an attached messages pack
	// -1 means we didn't find an attached to next message yet.
	int lowestAttachedItemTop = -1;

	auto userpicCallback = [&](not_null<Element*> view, int itemtop, int itembottom) {
		// Skip all service messages.
		if (view->data()->isService()) {
			return true;
		}

		if (view->bubbleless()) {
			return !view->hasPlainNameLine()
				|| method(
					view,
					view->plainUserpicGeometry().translated(0, itemtop));
		}

		if (lowestAttachedItemTop < 0 && view->isAttachedToNext()) {
			lowestAttachedItemTop = itemtop + view->marginTop();
		}

		// Call method on a userpic for all messages that have it and for those who are not showing it
		// because of their attachment to the next message if they are bottom-most visible.
		if (view->displayFromPhoto()
			|| (view->hasFromPhoto()
				&& view->isAttachedToNext()
				&& itembottom >= _visibleBottom)) {
			if (lowestAttachedItemTop < 0) {
				lowestAttachedItemTop = itemtop + view->marginTop();
			}
			// Attach userpic to the bottom of the visible area with the same margin as the last message.
			auto userpicMinBottomSkip = st::historyPaddingBottom + st::msgMargin.bottom();
			auto userpicBottom = std::min(
				itembottom - view->marginBottom(),
				_visibleBottom - userpicMinBottomSkip);

			// Do not let the userpic go above the attached messages pack top line.
			userpicBottom = std::max(
				userpicBottom,
				lowestAttachedItemTop + st::msgPhotoSize);

			// Call the template callback function that was passed
			// and return if it finished everything it needed.
			const auto geometry = QRect(
				st::historyPhotoLeft,
				userpicBottom - st::msgPhotoSize,
				st::msgPhotoSize,
				st::msgPhotoSize);
			if (!method(view, geometry)) {
				return false;
			}
		}

		// Forget the found top of the pack, search for the next one from scratch.
		if (!view->isAttachedToNext()) {
			lowestAttachedItemTop = -1;
		}

		return true;
	};

	enumerateItems<EnumItemsDirection::TopToBottom>(userpicCallback);
}

template <typename Method>
void ListWidget::enumerateDates(Method method) {
	// Find and remember the bottom of an single-day messages pack
	// -1 means we didn't find a same-day with previous message yet.
	auto lowestInOneDayItemBottom = -1;

	auto dateCallback = [&](not_null<Element*> view, int itemtop, int itembottom) {
		const auto item = view->data();
		if (lowestInOneDayItemBottom < 0 && view->isInOneDayWithPrevious()) {
			lowestInOneDayItemBottom = itembottom - view->marginBottom();
		}

		// Call method on a date for all messages that have it and for those who are not showing it
		// because they are in a one day together with the previous message if they are top-most visible.
		if (view->displayDate() || (!item->isEmpty() && itemtop <= _visibleTop)) {
			if (lowestInOneDayItemBottom < 0) {
				lowestInOneDayItemBottom = itembottom - view->marginBottom();
			}
			const auto collapsed = Ui::CollapseDateShift(
				collapseGaps(),
				itemtop);

			// Attach date to the top of the visible area with the same margin as it has in service message.
			auto dateTop = std::max(itemtop - collapsed, _visibleTop)
				+ st::msgServiceMargin.top();

			// Do not let the date go below the single-day messages pack bottom line.
			auto dateHeight = st::msgServicePadding.bottom() + st::msgServiceFont->height + st::msgServicePadding.top();
			dateTop = std::min(
				dateTop,
				lowestInOneDayItemBottom - dateHeight);

			// Call the template callback function that was passed
			// and return if it finished everything it needed.
			if (!method(view, itemtop, dateTop)) {
				return false;
			}
		}

		// Forget the found bottom of the pack, search for the next one from scratch.
		if (!view->isInOneDayWithPrevious()) {
			lowestInOneDayItemBottom = -1;
		}

		return true;
	};

	enumerateItems<EnumItemsDirection::BottomToTop>(dateCallback);
}

template <typename Method>
void ListWidget::enumerateForumThreadBars(Method method) {
	if (!_delegate->listShowForumThreadBars()) {
		return;
	}

	const auto skip = (_scrollDateOpacity.animating() || _scrollDateShown)
		? int(base::SafeRound(
			(_scrollDateOpacity.value(_scrollDateShown ? 1. : 0.)
				* (st::msgServicePadding.bottom()
					+ st::msgServiceFont->height
					+ st::msgServicePadding.top()
					+ st::msgServiceMargin.top()))))
		: 0;

	// Find and remember the bottom of an single-day messages pack
	// -1 means we didn't find a same-day with previous message yet.
	auto lowestInOneBunchItemBottom = -1;

	auto barCallback = [&](not_null<Element*> view, int itemtop, int itembottom) {
		const auto item = view->data();
		if (lowestInOneBunchItemBottom < 0 && view->isInOneBunchWithPrevious()) {
			lowestInOneBunchItemBottom = itembottom - view->marginBottom();
		}

		// Call method on a bar for all messages that have it and for those who are not showing it
		// because they are in a one day together with the previous message if they are top-most visible.
		if (view->displayForumThreadBar() || (!item->isEmpty() && itemtop <= _visibleTop)) {
			if (lowestInOneBunchItemBottom < 0) {
				lowestInOneBunchItemBottom = itembottom - view->marginBottom();
			}
			// Attach bar to the top of the visible area with the same margin as it has in service message.
			int barTop = std::max(
				itemtop + view->displayedDateHeight(),
				_visibleTop + skip)
				+ st::msgServiceMargin.top();

			// Do not let the bar go below the single-bar messages pack bottom line.
			int barHeight = st::msgServicePadding.bottom() + st::msgServiceFont->height + st::msgServicePadding.top();
			barTop = std::min(barTop, lowestInOneBunchItemBottom - barHeight);

			// Call the template callback function that was passed
			// and return if it finished everything it needed.
			if (!method(view, itemtop, barTop)) {
				return false;
			}
		}

		// Forget the found bottom of the pack, search for the next one from scratch.
		if (!view->isInOneBunchWithPrevious()) {
			lowestInOneBunchItemBottom = -1;
		}

		return true;
	};

	enumerateItems<EnumItemsDirection::BottomToTop>(barCallback);
}

template void ListWidget::enumerateDates(Tgw::ListTouch::Floating);
template void ListWidget::enumerateForumThreadBars(Tgw::ListTouch::Floating);

ListWidget::ListWidget(
	QWidget *parent,
	not_null<Main::Session*> session,
	not_null<ListDelegate*> delegate)
: RpWidget(parent)
, _delegate(delegate)
, _session(session)
, _emojiInteractions(std::make_unique<EmojiInteractions>(
	this,
	_delegate->listEmojiInteractionsParent(),
	session,
	[=](not_null<const Element*> view) { return itemTop(view); }))
, _context(_delegate->listContext())
, _inverted(_delegate->listInvertedOrder())
, _itemAverageHeight(itemMinimalHeight())
, _sendingLandingTimer([=] { checkSendingLanding(); })
, _pathGradient(
	MakePathShiftGradient(
		_delegate->listChatStyle(),
		[=] { update(); }))
, _reactionsManager(_delegate->listMakeReactionsManager(
	this,
	[=](QRect updated) { update(updated); }))
, _replyButtonManager(std::make_unique<ReplyButton::Manager>(
	[=](QRect updated) { update(updated); }))
, _translateTracker(MaybeTranslateTracker(_delegate->listTranslateHistory()))
, _readMetricsTracker(MaybeReadMetricsTracker(
	_delegate->listContext(),
	_delegate->listTranslateHistory(),
	_delegate))
, _scrollDateCheck([this] { scrollDateCheck(); })
, _applyUpdatedScrollState([this] { applyUpdatedScrollState(); })
, _selectEnabled(_delegate->listAllowsMultiSelect())
, _highlighter(
	&_session->data(),
	[=](const HistoryItem *item) { return viewForItem(item); },
	[=](const Element *view) { repaintItem(view); })
, _touchSelectTimer([=] { onTouchSelect(); })
, _widgetTouch(Tgw::ListTouch::Create(this))
, _widgetSelection(Tgw::ListSelection::Create(this))
, _touchScrollTimer([=] { onTouchScrollTimer(); })
, _touchElastic(_delegate->listScrollArea(), [=](QPoint d, bool pressed) {
	return _delegate->listScrollTo(_visibleTop - d.y(), !pressed);
})
, _middleClickAutoscroll(
		[=](int d) { _delegate->listScrollTo(_visibleTop + d, false); },
		[=](const QCursor &cursor) { setCursor(cursor); },
		[=] { mouseActionUpdate(QCursor::pos()); setCursor(_cursor); },
		[=] { return window()->isActiveWindow(); }) {
	setAttribute(Qt::WA_AcceptTouchEvents);
	setMouseTracking(true);
	setAccessibleName(tr::lng_sr_message_list(tr::now));
	if (const auto scroll = _delegate->listScrollArea()) {
		scroll->lockWheelDirection();
		const auto crossAxis = [=](QPoint delta, Qt::ScrollPhase phase) {
			return consumeScrollAction(delta, phase);
		};
		const auto wheelProcess = [=](not_null<QWheelEvent*> e) {
			return processSendingLandingWheel(e);
		};
		scroll->setCrossAxisWheelProcess(crossAxis);
		scroll->setCustomWheelProcess(wheelProcess);
		Tgw::ListScroll::WatchInput(
			scroll,
			crl::guard(this, [=] {
				Tgw::ListScroll::Input(this);
				registerReadMetricsActivity();
			}),
			crossAxis,
			true,
			wheelProcess);
	}
	if (_readMetricsTracker) {
		Core::App().inAppKeyPressed(
		) | rpl::on_next([=] {
			registerReadMetricsActivity();
		}, lifetime());
	}

	_scrollDateHideTimer.setCallback([this] { scrollDateHideByTimer(); });

	if (const auto window = controllerOrNull()) {
		using PlayRequest = ChatHelpers::EmojiInteractionPlayRequest;
		window->emojiInteractions().playRequests(
		) | rpl::filter([=](const PlayRequest &request) {
			return (viewForItem(request.item) != nullptr)
				&& window->widget()->isActive();
		}) | rpl::on_next([=](PlayRequest &&request) {
			if (const auto view = viewForItem(request.item)) {
				_emojiInteractions->play(std::move(request), view);
			}
		}, lifetime());
		_emojiInteractions->playStarted(
		) | rpl::on_next([=](QString &&emoji) {
			if (const auto history = _delegate->listTranslateHistory()) {
				window->emojiInteractions().playStarted(
					history->peer,
					std::move(emoji));
			}
		}, lifetime());
		window->gifPauseLevelChanged(
		) | rpl::on_next([=] {
			if (!window->isGifPausedAtLeastFor(Window::GifPauseReason::Any)) {
				update();
			}
		}, lifetime());
	}

	Dialogs::Ui::SubscribeToVideoUserpicsPowerSaving(this, &_videoUserpics);

	_session->data().viewRepaintRequest(
	) | rpl::on_next([this](Data::RequestViewRepaint data) {
		if (data.view->delegate() == this) {
			repaintItem(data.view, data.rect);
		}
	}, lifetime());
	_session->data().histories().pendingMessages().changes(
	) | rpl::on_next([=](not_null<History*> history) {
		auto changed = false;
		for (const auto &view : _items) {
			if (view->history() == history) {
				view->setPendingResize();
				changed = true;
			}
		}
		if (changed) {
			saveScrollState();
			_resizePending = true;
			updateItemsGeometry();
			update();
		}
	}, lifetime());
	_session->data().viewResizeRequest(
	) | rpl::on_next([this](auto view) {
		if (view->delegate() == this) {
			resizeItem(view);
		}
	}, lifetime());
	_session->data().viewHeightAdjusted(
	) | rpl::on_next([this](Data::Session::ViewHeightAdjusted data) {
		if (data.view->delegate() == this) {
			viewHeightAdjusted(data.view);
		}
	}, lifetime());
	_session->data().itemViewRefreshRequest(
	) | rpl::on_next([this](auto item) {
		if (const auto view = viewForItem(item)) {
			refreshItem(view);
		}
	}, lifetime());
	_session->data().itemShowHighlightRequest(
	) | rpl::on_next([this](auto item) {
		showItemHighlight(item);
	}, lifetime());
	_session->data().viewLayoutChanged(
	) | rpl::on_next([this](auto view) {
		if (view->delegate() == this) {
			markReadMetricsStale();
			if (view->isUnderCursor()) {
				mouseActionUpdate();
			}
		}
	}, lifetime());
	_session->data().itemDataChanges(
	) | rpl::on_next([=](not_null<HistoryItem*> item) {
		if (const auto view = viewForItem(item)) {
			view->itemDataChanged();
		}
	}, lifetime());

	_session->downloaderTaskFinished(
	) | rpl::on_next([=] {
		update();
	}, lifetime());

	_session->data().peerDecorationsUpdated(
	) | rpl::on_next([=] {
		update();
	}, lifetime());

	_session->data().itemRemoved(
	) | rpl::on_next([=](not_null<const HistoryItem*> item) {
		itemRemoved(item);
	}, lifetime());

	setupThanosEffect();

	using MessageUpdateFlag = Data::MessageUpdate::Flag;
	_session->changes().realtimeMessageUpdates(
		MessageUpdateFlag::NewUnreadReaction
	) | rpl::on_next([=](const Data::MessageUpdate &update) {
		maybeMarkReactionsRead(update.item);
	}, lifetime());

	if (const auto history = _delegate->listTranslateHistory()) {
		_session->changes().historyUpdates(
			history,
			Data::HistoryUpdate::Flag::TranslatedTo
		) | rpl::on_next([=] {
			update();
		}, lifetime());
	}

	_session->data().itemVisibilityQueries(
	) | rpl::filter([=](
			const Data::Session::ItemVisibilityQuery &query) {
		return !query.view || isVisible();
	}) | rpl::on_next([=](
			const Data::Session::ItemVisibilityQuery &query) {
		if (const auto view = viewForItem(query.item)) {
			const auto top = itemTop(view);
			if ((!query.view || (query.view == view))
				&& top >= 0
				&& top + view->height() > _visibleTop
				&& top < _visibleBottom) {
				*query.isVisible = true;
			}
		}
	}, lifetime());

	if (_reactionsManager) {
		_reactionsManager->chosen(
		) | rpl::on_next([=](ChosenReaction reaction) {
			_reactionsManager->updateButton({});
			reactionChosen(reaction);
		}, lifetime());

		Reactions::SetupManagerList(
			_reactionsManager.get(),
			_reactionsItem.value());

		Core::App().settings().cornerReactionValue(
		) | rpl::on_next([=](bool value) {
			_useCornerReaction = value;
			if (!value) {
				_reactionsManager->updateButton({});
			}
		}, lifetime());
	}

	if (_replyButtonManager) {
		Core::App().settings().cornerReplyValue(
		) | rpl::on_next([=](bool value) {
			_useCornerReply = value;
			if (!value) {
				_replyButtonManager->updateButton({});
			}
		}, lifetime());
	}

	rpl::combine(
		_delegate->listChatWideValue(),
		_delegate->listBubblelessIncomingValue()
	) | rpl::on_next([=](bool wide, bool bubbleless) {
		_isChatWide = wide && !bubbleless;
		const auto was = std::exchange(_bubblelessIncoming, bubbleless);
		if (_overlayHost) {
			_overlayHost->hide();
		}
		if (was != bubbleless && _itemsWidth > 0) {
			applyBubblelessIncoming();
		}
	}, lifetime());

	_selectScroll.scrolls(
	) | rpl::on_next([=](int d) {
		delegate->listScrollTo(_visibleTop + d, false);
	}, lifetime());

	setupHighlightedMenuShortcut();
}

Main::Session &ListWidget::session() const {
	return *_session;
}

not_null<Window::SessionController*> ListWidget::controller() const {
	return _delegate->listWindow();
}

Window::SessionController *ListWidget::controllerOrNull() const {
	return _delegate->listWindowOrNull();
}

not_null<ListDelegate*> ListWidget::delegate() const {
	return _delegate;
}

void ListWidget::refreshViewer() {
	_viewerLifetime.destroy();
	_refreshingViewer = true;
	const auto hold = _firstContentShown
		? nullptr
		: _viewerLifetime.make_state<FirstContentHold>();
	if (hold) {
		hold->timer.setCallback([=] {
			scheduleFirstContentRelease(hold);
		});
	}
	_delegate->listSource(
		_aroundPosition,
		_idsLimit,
		_idsLimit
	) | rpl::on_next([=](Data::MessagesSlice &&slice) {
		if (hold && !_firstContentShown) {
			hold->slice = std::move(slice);
			checkFirstContentHold(hold);
		} else {
			applyViewerSlice(std::move(slice));
		}
	}, _viewerLifetime);
}

void ListWidget::applyViewerSlice(Data::MessagesSlice &&slice) {
	_refreshingViewer = false;
	std::swap(_slice, slice);
	refreshRows(slice);
}

void ListWidget::checkFirstContentHold(not_null<FirstContentHold*> hold) {
	Expects(hold->slice.has_value());

	if (hold->releasePending) {
		return;
	}
	auto empty = true;
	auto waitFor = base::flat_set<not_null<PeerData*>>();
	for (const auto &id : hold->slice->ids) {
		if (const auto item = session().data().message(id)) {
			empty = false;
			if (const auto peer = FirstRevealWaitPeer(item)) {
				waitFor.emplace(peer);
			}
		}
	}
	const auto now = crl::now();
	if (!waitFor.empty()) {
		if (!_firstContentDeadline) {
			_firstContentDeadline = now + kFirstRevealTimeout;
		}
		if (now < _firstContentDeadline) {
			for (const auto &peer : waitFor) {
				if (hold->watched.emplace(peer).second) {
					peer->barSettingsValue(
					) | rpl::to_empty | rpl::on_next([=] {
						scheduleFirstContentRelease(hold);
					}, hold->lifetime);
				}
			}
			if (!hold->timer.isActive()) {
				hold->timer.callOnce(_firstContentDeadline - now);
			}
			return;
		}
	}
	if (!empty) {
		_firstContentShown = true;
		hold->timer.cancel();
		hold->lifetime.destroy();
	}
	applyViewerSlice(*base::take(hold->slice));
}

void ListWidget::scheduleFirstContentRelease(
		not_null<FirstContentHold*> hold) {
	hold->releasePending = true;
	const auto generation = ++hold->generation;
	crl::on_main(hold, [=] {
		if (hold->generation != generation) {
			return;
		}
		crl::on_main(hold, [=] {
			if (hold->generation != generation) {
				return;
			}
			hold->releasePending = false;
			if (hold->slice) {
				checkFirstContentHold(hold);
			}
		});
	});
}

void ListWidget::refreshRows(const Data::MessagesSlice &old) {
	Expects(_viewsCapacity.empty());

	if (_thanosController) {
		// Main history drops the view before itemRemoved() fires.
		_thanosController->commitAnnouncedRemovals([&](FullMsgId id) {
			return ranges::find(_slice.ids, id) == end(_slice.ids);
		});
		_thanosController->resetScrollBaseline();
	}

	saveScrollState();
	const auto saved = Tgw::ListScroll::CaptureSaved(this);

	const auto wasKnownTillEnd = _itemsKnownTillEnd;
	const auto scrolledTillEnd = _itemsKnownTillEnd
		&& atNewestEdge()
		&& (_visibleBottom > _visibleTop);

	const auto addedToEndFrom = (old.skippedAfter == 0
		&& (_slice.skippedAfter == 0)
		&& !old.ids.empty())
		? ranges::find(_slice.ids, old.ids.back())
		: end(_slice.ids);
	const auto addedToEndCount = std::max(
		int(end(_slice.ids) - addedToEndFrom),
		1
	) - 1;

	auto shiftAnchor = (HistoryItem*)nullptr;
	auto shiftAnchorBottom = 0;
	if (_thanosController && !_thanosController->renderGaps().empty()) {
		for (const auto &view : _items) {
			const auto id = view->data()->fullId();
			if (ranges::find(_slice.ids, id) != end(_slice.ids)) {
				shiftAnchor = view->data();
				shiftAnchorBottom = view->y() + view->height();
				break;
			}
		}
	}

	auto destroyingBarElement = _bar.element;
	auto clearingOverElement = _overElement;
	_itemsKnownTillEnd = (_slice.skippedAfter == 0);
	_resizePending = true;
	_items.clear();
	_items.reserve(_slice.ids.size());
	std::swap(_views, _viewsCapacity);
	auto nearestIndex = -1;
	const auto pushItem = [&](const FullMsgId &fullId) {
		if (const auto item = session().data().message(fullId)) {
			if (_slice.nearestToAround == fullId) {
				nearestIndex = int(_items.size());
			}
			const auto view = enforceViewForItem(item, _viewsCapacity);
			_items.push_back(view);
			if (destroyingBarElement == view) {
				destroyingBarElement = nullptr;
			}
			if (clearingOverElement == view) {
				clearingOverElement = nullptr;
			}
		}
	};
	if (_inverted) {
		for (const auto &fullId : ranges::views::reverse(_slice.ids)) {
			pushItem(fullId);
		}
	} else {
		for (const auto &fullId : _slice.ids) {
			pushItem(fullId);
		}
	}
	if (_translateTracker) {
		_translateTracker->addBunchFrom(_items);
	}
	const auto revealCount = _inverted
		? 0
		: std::min(addedToEndCount, int(_items.size()));
	for (auto e = end(_items), i = e - revealCount; i != e; ++i) {
		const auto item = (*i)->data();
		const auto streamed = item->history()->streamedDraftsIfExists();
		if (!item->isSponsored()
			&& (!streamed || !streamed->hasFor(item))) {
			_itemRevealPending.emplace(*i);
		}
	}
	updateAroundPositionFromNearest(nearestIndex);

	updateItemsGeometry();

	if (shiftAnchor) {
		// Prepended slice moves every item, gap coordinate follows it.
		if (const auto view = viewForItem(shiftAnchor)) {
			_thanosController->shiftGaps(
				view->y() + view->height() - shiftAnchorBottom);
		}
	}

	if (clearingOverElement) {
		_overElement = nullptr;
	}
	if (destroyingBarElement) {
		destroyingBarElement->destroyUnreadBar();
		_bar.element = nullptr;
	}

	for (const auto &[item, view] : _viewsCapacity) {
		if (const auto raw = view.get()) {
			viewReplaced(raw, nullptr);
		}
	}
	_viewsCapacity.clear();

	pruneAccessibilityIdentities();

	if (scrolledTillEnd && addedToEndCount > 0) {
		_delegate->listItemsAddedToEnd(_items, addedToEndCount);
	}
	const auto markLastAsRead = (scrolledTillEnd && markingMessagesRead());
	checkUnreadBarCreation(markLastAsRead);
	Tgw::ListScroll::Keep(this, saved);
	restoreScrollState();
	if (_sendingLanding.active) {
		auto &landing = _sendingLanding;
		auto inserted = !wasKnownTillEnd && _itemsKnownTillEnd;
		for (auto i = begin(landing.landed); i != end(landing.landed);) {
			if (viewForItem(*i)) {
				++i;
			} else {
				// Dropped from the slice, it lands again when it is back.
				landing.pending.emplace(*i);
				i = landing.landed.erase(i);
			}
		}
		for (auto i = begin(landing.pending); i != end(landing.pending);) {
			if (viewForItem(*i)) {
				inserted = true;
				landing.landed.emplace(*i);
				i = landing.pending.erase(i);
			} else {
				++i;
			}
		}
		if (inserted) {
			landInsertedSending();
		}
	}
	if (Ui::ReleaseItemRevealLift(_itemRevealLift)) {
		revealItemsCallback();
	}
	const auto sendingAnimation = _delegate->listSendingAnimation();
	if (sendingAnimation && !_inverted) {
		sendingAnimation->startPendingFlights(
			_items,
			[=](auto item, bool textOnly) {
				startMessageSendingAnimation(item, textOnly);
			});
	}
	if (!_itemsRevealHeight) {
		mouseActionUpdate(QCursor::pos());
	}
	if (_emptyInfo) {
		_emptyInfo->setVisible(isEmpty());
	}
	checkActivation();
	checkAnnounceFirstMessages();
	_delegate->listContentRefreshed();
}

void ListWidget::rememberScrollAnchor() {
	if (!_scrollTopState.item && !_items.empty()) {
		const auto top = findItemByY(_visibleTop);
		_scrollTopState.item = top->data()->position();
		_scrollTopState.shift = _visibleTop - itemTop(top);
	}
}

bool ListWidget::appendToEnd(not_null<HistoryItem*> item) {
	if (_slice.skippedAfter != 0
		|| ranges::contains(_slice.ids, item->fullId())) {
		return false;
	}
	rememberScrollAnchor();
	const auto old = _slice;
	_slice.ids.push_back(item->fullId());
	refreshRows(old);
	return true;
}

bool ListWidget::insertAfter(
		not_null<HistoryItem*> after,
		not_null<HistoryItem*> item) {
	if (ranges::contains(_slice.ids, item->fullId())) {
		return false;
	}
	const auto i = ranges::find(_slice.ids, after->fullId());
	if (i == end(_slice.ids)) {
		return false;
	}
	const auto index = int(i - begin(_slice.ids));
	rememberScrollAnchor();
	const auto old = _slice;
	_slice.ids.insert(begin(_slice.ids) + index + 1, item->fullId());
	refreshRows(old);
	return true;
}

ListWidget::InjectAfterLookup ListWidget::lookupInjectAfter(
		HistoryItem *anchor,
		int minCount,
		int minHeight) const {
	const auto from = anchor
		? ranges::find(_items, anchor, [](not_null<Element*> view) {
			return view->data().get();
		})
		: _bar.element
		? ranges::find(_items, not_null{ _bar.element })
		: end(_items);
	if (from == end(_items)) {
		return {};
	}
	auto count = 0;
	auto height = 0;
	auto i = from;
	while ((count < minCount) || (height < minHeight)) {
		++i;
		if (i == end(_items)) {
			return {
				.after = _items.back()->data().get(),
				.ranOffEnd = true,
			};
		}
		++count;
		height += (*i)->height();
	}
	const auto date = (*i)->data()->date();
	while ((i + 1) != end(_items)
		&& (*(i + 1))->data()->date() == date) {
		++i;
	}
	return {
		.after = (*i)->data().get(),
		.ranOffEnd = ((i + 1) == end(_items)) && !_itemsKnownTillEnd,
	};
}

std::optional<int> ListWidget::scrollTopForPosition(
		Data::MessagePosition position) const {
	auto messageUnknown = !position.date && position.fullId;
	if (messageUnknown) {
		if (const auto item = session().data().message(position.fullId)) {
			position = item->position();
			messageUnknown = false;
		}
	}
	if (position == Data::UnreadMessagePosition) {
		if (_bar.element && !_bar.hidden && _bar.focus) {
			const auto shift = st::lineWidth + st::historyUnreadBarMargin;
			return itemTop(_bar.element) + shift;
		}
		position = Data::MaxMessagePosition;
	}
	if (_visibleTop >= _visibleBottom) {
		return std::nullopt;
	} else if (position == Data::MaxMessagePosition) {
		if (_inverted) {
			if (loadedAtTop()) {
				return 0;
			}
		} else if (loadedAtBottom()) {
			return height() - (_visibleBottom - _visibleTop);
		}
		return std::nullopt;
	} else if (!_items.empty()
		&& (_aroundPosition == position
			|| _initialAroundPosition == position)
		&& messageUnknown) {
		if (_refreshingViewer) {
			return std::nullopt;
		}
		const auto available = _visibleBottom - _visibleTop;
		return std::max((height() / 2) - available / 2, 0);
	} else if (_items.empty()
		|| isBelowPosition(position)
		|| isAbovePosition(position)) {
		return std::nullopt;
	}
	const auto index = findNearestItem(position);
	const auto view = _items[index];
	return scrollTopForView(view);
}

std::optional<int> ListWidget::scrollTopForView(
		not_null<Element*> view) const {
	if (view->isHiddenByGroup()) {
		if (const auto group = session().data().groups().find(view->data())) {
			if (const auto leader = viewForItem(group->items.front())) {
				if (!leader->isHiddenByGroup()) {
					return scrollTopForView(leader);
				}
			}
		}
	}
	const auto top = view->y();
	const auto height = view->height();
	const auto available = _visibleBottom - _visibleTop;
	const auto heightLeft = (available - height);
	if (heightLeft >= 0) {
		return std::max(top - (heightLeft / 2), 0);
	}
	const auto highlight = _highlighter.state(view->data());
	if (const auto range = FindHighlightYRange(view, highlight)) {
		return AdjustScrollForRange(top, available, range);
	}
	return top;
}

void ListWidget::scrollTo(
		int scrollTop,
		Data::MessagePosition attachPosition,
		int delta,
		AnimatedScroll type,
		Fn<std::optional<int>()> placement,
		crl::time duration) {
	_scrollToAnimation.stop();
	_scrollToBottomAnimation = false;
	if (_kept) {
		_kept->holding = false;
	}
	if (!delta || _items.empty() || type == AnimatedScroll::None) {
		_delegate->listScrollTo(scrollTop);
		return;
	}
	const auto transition = (type == AnimatedScroll::Full)
		? anim::sineInOut
		: anim::easeOutCubic;
	const auto consumed = [=] {
		return Tgw::ListScroll::Consumed(this);
	};
	const auto inputs = [=] {
		return Tgw::ListScroll::Inputs(this);
	};
	if (delta > 0 && scrollTop == height() - (_visibleBottom - _visibleTop)) {
		// Animated scroll to bottom.
		_scrollToBottomAnimation = true;
		_scrollToFlight.start(-delta, 0, consumed, consumed(), inputs, nullptr);
		_scrollToFlight.animate(
			&_scrollToAnimation,
			[=] { scrollToAnimationCallback(FullMsgId(), 0); },
			-delta,
			0,
			duration ? duration : st::slideDuration,
			transition);
		return;
	}
	const auto index = findNearestItem(attachPosition);
	Assert(index >= 0 && index < int(_items.size()));
	const auto attachToId = _items[index]->data()->fullId();
	const auto initial = scrollTop - delta;
	const auto count = consumed();
	_delegate->listScrollTo(initial);

	const auto attachTo = viewForItem(attachToId);
	if (!attachTo) {
		return;
	}
	const auto attachToTop = itemTop(attachTo);
	const auto relativeStart = initial - attachToTop;
	const auto relativeFinish = scrollTop - attachToTop;
	_scrollToFlight.start(
		relativeStart,
		relativeFinish,
		consumed,
		count,
		inputs,
		std::move(placement));
	_scrollToFlight.animate(
		&_scrollToAnimation,
		[=] { scrollToAnimationCallback(attachToId, relativeFinish); },
		relativeStart,
		relativeFinish,
		duration ? duration : st::slideDuration,
		transition);
}

bool ListWidget::animatedScrolling() const {
	return _scrollToAnimation.animating();
}

bool ListWidget::scrollingToBottom() const {
	return _scrollToBottomAnimation && _scrollToAnimation.animating();
}

void ListWidget::scrollToCurrentVoiceMessage(
		FullMsgId fromId,
		FullMsgId toId) {
	const auto from = viewForItem(fromId);
	const auto to = viewForItem(toId);
	if (!from || !to) {
		return;
	}
	const auto fromTop = itemTop(from);
	const auto fromBottom = fromTop + from->height();
	if (fromBottom <= _visibleTop || fromTop >= _visibleBottom) {
		return;
	}
	const auto toTop = itemTop(to);
	const auto toBottom = toTop + to->height();
	const auto partlyAbove = (toTop < _visibleTop)
		&& (toBottom < _visibleBottom);
	const auto partlyBelow = (toTop > _visibleTop)
		&& (toBottom > _visibleBottom);
	if (!partlyAbove && !partlyBelow) {
		return;
	}
	_explicitNavigations.fire_copy(toId);
	clearKeptPosition();
	const auto scrollTop = scrollTopForView(to);
	if (!scrollTop) {
		return;
	}
	scrollTo(
		*scrollTop,
		to->data()->position(),
		*scrollTop - _visibleTop,
		AnimatedScroll::Part,
		Tgw::ListScroll::Placement(this, to->data()->position()));
}

void ListWidget::scrollToAnimationCallback(
		FullMsgId attachToId,
		int relativeTo) {
	const auto apply = [=](int top) {
		_delegate->listScrollTo(top);
	};
	if (!attachToId) {
		// Animated scroll to bottom.
		_scrollToFlight.frame(
			height() - (_visibleBottom - _visibleTop),
			_scrollToAnimation.value(0),
			_visibleTop,
			!_scrollToAnimation.animating(),
			apply);
		return;
	}
	const auto attachTo = session().data().message(attachToId);
	const auto attachToView = viewForItem(attachTo);
	if (!attachToView) {
		_scrollToAnimation.stop();
	} else {
		_scrollToFlight.frame(
			itemTop(attachToView),
			_scrollToAnimation.value(relativeTo),
			_visibleTop,
			!_scrollToAnimation.animating(),
			apply);
	}
}

bool ListWidget::isAbovePosition(Data::MessagePosition position) const {
	if (_items.empty() || loadedAtBottom()) {
		return false;
	}
	const auto bottomPosition = _items.back()->data()->position();
	return _inverted
		? (bottomPosition > position)
		: (bottomPosition < position);
}

bool ListWidget::isBelowPosition(Data::MessagePosition position) const {
	if (_items.empty() || loadedAtTop()) {
		return false;
	}
	const auto topPosition = _items.front()->data()->position();
	return _inverted
		? (topPosition < position)
		: (topPosition > position);
}

void ListWidget::highlightMessage(
		FullMsgId itemId,
		const MessageHighlightId &highlight) {
	if (const auto view = viewForItem(itemId)) {
		_highlighter.highlight({ view->data(), highlight });
	}
}

void ListWidget::showAroundPosition(
		Data::MessagePosition position,
		Fn<bool()> overrideInitialScroll) {
	clearKeptPosition();
	_aroundPosition = position;
	_aroundIndex = -1;
	_overrideInitialScroll = std::move(overrideInitialScroll);
	refreshViewer();
}

void ListWidget::overrideInitialScroll(Fn<bool()> callback) {
	_overrideInitialScroll = std::move(callback);
}

bool ListWidget::jumpToBottomInsteadOfUnread() const {
	// If we want to jump to unread, but we're at the unread already,
	// then jump to the end of the list.
	//
	// That means there is no read inbox messages below us.
	const auto firstReadMessage = [&]() -> Element* {
		for (const auto &view : ranges::views::reverse(_items)) {
			const auto item = view->data();
			if (item->isRegular()
				&& (item->out()
					|| !_delegate->listElementShownUnread(view))) {
				return view;
			}
		}
		return nullptr;
	}();
	return !firstReadMessage || (itemTop(firstReadMessage) < _visibleBottom);
}

void ListWidget::showAtPosition(
		Data::MessagePosition position,
		const Window::SectionShow &params,
		Fn<void(bool found)> done) {
	clearKeptPosition();
	const auto showAtUnread = (position == Data::UnreadMessagePosition);
	if (position != Data::MaxMessagePosition) {
		cancelSendingLanding();
	}

	if (showAtUnread && jumpToBottomInsteadOfUnread()) {
		clearUnreadBar();
		checkUnreadBarCreation();
		showAtPosition(Data::MaxMessagePosition, params, std::move(done));
		return;
	}

	if (position.fullId.peer && position.fullId.msg) {
		if (const auto item = session().data().message(position.fullId)) {
			position = item->position();
		}
	}

	if (showAtUnread) {
		showAroundPosition(position, [=] {
			clearUnreadBar();
			checkUnreadBarCreation();
			return showAtPositionNow(position, params, done);
		});
	} else if (!showAtPositionNow(position, params, done)) {
		const auto targetAbove = isBelowPosition(position);
		const auto targetBelow = isAbovePosition(position);
		showAroundPosition(position, [=] {
			if ((targetAbove || targetBelow)
				&& (params.animated != anim::type::instant)) {
				if (const auto to = scrollTopForPosition(position)) {
					const auto screen = _visibleBottom - _visibleTop;
					_delegate->listScrollTo(targetAbove
						? (*to + screen)
						: (*to - screen));
				}
			}
			return showAtPositionNow(position, params, done);
		});
	}
}

void ListWidget::clearUnreadBar() {
	_barItemId = FullMsgId();
	if (!_bar.element) {
		_bar = {};
		return;
	}
	_bar.element->destroyUnreadBar();
	const auto i = ranges::find(_items, not_null{ _bar.element });
	Assert(i != end(_items));
	refreshAttachmentsAtIndex(i - begin(_items));
	_bar = {};
}

bool ListWidget::unreadBelowVisibleBottom(
		not_null<History*> history,
		MsgId readTill) const {
	auto result = false;
	for (const auto &view : ranges::views::reverse(_items)) {
		const auto item = view->data();
		if (item->history() != history
			|| !item->isRegular()
			|| item->out()) {
			continue;
		} else if (item->id <= readTill) {
			break;
		} else if (itemTop(view) < _visibleBottom) {
			return false;
		}
		result = true;
	}
	return result;
}

bool ListWidget::showAtPositionNow(
		Data::MessagePosition position,
		const Window::SectionShow &params,
		Fn<void(bool found)> done) {
	_explicitNavigations.fire(position.fullId.peer
		? position.fullId
		: FullMsgId());
	clearKeptPosition();
	auto scrollTop = scrollTopForPosition(position);
	if (!scrollTop.has_value()) {
		return false;
	}
	if (position != Data::MaxMessagePosition
		&& position != Data::UnreadMessagePosition) {
		const auto item = session().data().message(position.fullId);
		const auto mayScrollToPart = !params.highlight.empty()
			|| (item && item->groupId());
		highlightMessage(position.fullId, params.highlight);
		if (mayScrollToPart) {
			scrollTop = scrollTopForPosition(position);
			Assert(scrollTop.has_value());
		}
	}
	const auto attachTo = (position != Data::UnreadMessagePosition)
		? position
		: (_bar.element && !_bar.hidden && _bar.focus)
		? _bar.element->data()->position()
		: Data::MaxMessagePosition;
	computeScrollTo(
		*scrollTop,
		attachTo,
		params.animated,
		Tgw::ListScroll::Placement(this, position));
	if (done) {
		const auto found = !position.fullId.peer
			|| !IsServerMsgId(position.fullId.msg)
			|| viewForItem(position.fullId);
		done(found);
	}
	return true;
}

void ListWidget::computeScrollTo(
		int to,
		Data::MessagePosition position,
		anim::type animated,
		Fn<std::optional<int>()> placement,
		crl::time duration) {
	const auto currentScrollHeight = (_visibleBottom - _visibleTop);
	const auto currentScrollTop = _visibleTop;
	const auto wanted = std::max(
		std::min(to, height() - currentScrollHeight),
		0);
	const auto fullDelta = (wanted - currentScrollTop);
	const auto limit = currentScrollHeight;
	const auto scrollDelta = std::clamp(fullDelta, -limit, limit);
	const auto type = (animated == anim::type::instant)
		? AnimatedScroll::None
		: (std::abs(fullDelta) > limit)
		? AnimatedScroll::Part
		: AnimatedScroll::Full;
	scrollTo(
		wanted,
		position,
		scrollDelta,
		type,
		std::move(placement),
		duration);
}

void ListWidget::checkUnreadBarCreation(bool markLastAsRead) {
	if (_bar.element) {
		return;
	} else if (_barItemId) {
		const auto id = [](not_null<Element*> view) {
			return view->data()->fullId();
		};
		const auto i = ranges::find(_items, _barItemId, id);
		if (i == end(_items)) {
			return;
		}
		_bar.element = *i;
	} else {
		auto data = _delegate->listMessagesBar(
			_items,
			markLastAsRead);
		if (!data.bar.element) {
			return;
		}
		_bar = std::move(data.bar);
		_barItemId = _bar.element->data()->fullId();
		_barText = std::move(data.text);
	}
	if (!_bar.hidden) {
		_bar.element->createUnreadBar(_barText.value());
		const auto i = ranges::find(_items, not_null{ _bar.element });
		Assert(i != end(_items));
		refreshAttachmentsAtIndex(i - begin(_items));
	}
}

void ListWidget::saveScrollState() {
	if (!_scrollTopState.item) {
		_scrollTopState = countScrollState();
	}
}

void ListWidget::restoreScrollState() {
	if (_items.empty()) {
		return;
	}
	auto overridden = false;
	if (_overrideInitialScroll) {
		// an animated jump starts from the old viewport, not its stale offset
		applyScrollTopState();
		overridden = base::take(_overrideInitialScroll)();
	}
	if (overridden || applyKeptPosition()) {
		_scrollTopState = ScrollTopState();
		_scrollInited = true;
		return;
	}
	if (!_scrollTopState.item) {
		if (!_bar.element || _bar.hidden || !_bar.focus || _scrollInited) {
			return;
		}
		_scrollInited = true;
		_scrollTopState.item = _bar.element->data()->position();
		_scrollTopState.shift = st::lineWidth
			+ st::historyUnreadBarMargin
			+ _bar.element->displayedDateHeight();
	}
	applyScrollTopState();
	_scrollTopState = ScrollTopState();
}

void ListWidget::applyScrollTopState() {
	if (!_scrollTopState.item) {
		return;
	}
	const auto index = findNearestItem(_scrollTopState.item);
	if (index >= 0) {
		const auto view = _items[index];
		auto newVisibleTop = itemTop(view) + _scrollTopState.shift;
		if (_visibleTop != newVisibleTop) {
			_delegate->listScrollTo(newVisibleTop);
		}
	}
}

Fn<Element*(const HistoryItem*)> ListWidget::viewLookup() const {
	return [list = QPointer(this)](const HistoryItem *item) {
		return list ? list->viewForItem(item) : nullptr;
	};
}

Element *ListWidget::viewForItem(FullMsgId itemId) const {
	if (const auto item = session().data().message(itemId)) {
		return viewForItem(item);
	}
	return nullptr;
}

Element *ListWidget::viewForItem(const HistoryItem *item) const {
	if (item) {
		if (_aboutView && _aboutView->item() == item) {
			return _aboutView->view();
		}
		if (const auto i = _views.find(item); i != _views.end()) {
			return i->second.get();
		}
	}
	return nullptr;
}

not_null<Element*> ListWidget::enforceViewForItem(
		not_null<HistoryItem*> item,
		ViewsMap &old) {
	if (const auto i = old.find(item); i != end(old)) {
		if (i->second) {
			return _views.emplace(
				item,
				base::take(i->second)).first->second.get();
		} else if (const auto j = _views.find(item); j != end(_views)) {
			return j->second.get();
		}
	}
	const auto &[i, ok] = _views.emplace(
		item,
		item->createView(this));
	return i->second.get();
}

void ListWidget::updateAroundPositionFromNearest(int nearestIndex) {
	if (nearestIndex < 0) {
		_aroundIndex = -1;
		return;
	}
	const auto isGoodIndex = [&](int index) {
		Expects(index >= 0 && index < _items.size());

		return _delegate->listIsGoodForAroundPosition(_items[index]);
	};
	_aroundIndex = [&] {
		for (auto index = nearestIndex; index < _items.size(); ++index) {
			if (isGoodIndex(index)) {
				return index;
			}
		}
		for (auto index = nearestIndex; index != 0;) {
			if (isGoodIndex(--index)) {
				return index;
			}
		}
		return -1;
	}();
	if (_aroundIndex < 0) {
		return;
	}
	const auto newPosition = _items[_aroundIndex]->data()->position();
	if (_aroundPosition != newPosition) {
		_initialAroundPosition = _aroundPosition;
		_aroundPosition = newPosition;
		crl::on_main(this, [=] { refreshViewer(); });
	}
}

Element *ListWidget::viewByPosition(Data::MessagePosition position) const {
	const auto index = findNearestItem(position);
	const auto result = (index < 0) ? nullptr : _items[index].get();
	return (position == Data::MinMessagePosition
		|| position == Data::MaxMessagePosition
		|| (result && result->data()->position() == position))
		? result
		: nullptr;
}

int ListWidget::findNearestItem(Data::MessagePosition position) const {
	if (_items.empty()) {
		return -1;
	}
	const auto after = ranges::find_if(
		_items,
		[&](not_null<Element*> view) {
			const auto itemPosition = view->data()->position();
			return _inverted
				? (itemPosition <= position)
				: (itemPosition >= position);
		});
	return (after == end(_items))
		? int(_items.size() - 1)
		: int(after - begin(_items));
}

void ListWidget::visibleTopBottomUpdated(
		int visibleTop,
		int visibleBottom) {
	if (!(visibleTop < visibleBottom)) {
		return;
	} else if (keepsPosition()
		&& !_ownScroll
		&& (keptScrollTop() != visibleTop)) {
		_kept->holding = false;
	}

	const auto initializing = !(_visibleTop < _visibleBottom);
	const auto scrolledUp = (visibleTop < _visibleTop);
	_visibleTop = visibleTop;
	_visibleBottom = visibleBottom;
	markReadMetricsStale();

	// Unload userpics.
	if (_userpics.size() > kClearUserpicsAfter) {
		_userpicsCache = std::move(_userpics);
	}

	if (initializing) {
		checkUnreadBarCreation();
	}
	updateVisibleTopItem();
	if (scrolledUp) {
		_scrollDateAfterDayCrossing = false;
		_scrollDateCheck.call();
	} else {
		scrollDateCheckDownward();
	}
	_delegate->listVisibleAreaUpdated();
	session().data().itemVisibilitiesUpdated();
	_applyUpdatedScrollState.call();

	_emojiInteractions->visibleAreaUpdated(_visibleTop, _visibleBottom);
	if (_overlayHost) {
		_overlayHost->updatePosition();
	}
}

void ListWidget::applyUpdatedScrollState() {
	if (!atNewestEdge()
		&& !keepsBottomForSending()
		&& Ui::ReleaseItemRevealLift(_itemRevealLift)) {
		revealItemsCallback();
	}
	if (_context == Context::History
		&& _itemsKnownTillEnd
		&& atNewestEdge()
		&& isVisible()) {
		checkActivation();
	}
	checkMoveToOtherViewer();
}

bool ListWidget::atNewestEdge() const {
	return _inverted ? (_visibleTop == 0) : (_visibleBottom == height());
}

void ListWidget::updateVisibleTopItem() {
	if (_itemsKnownTillEnd && atNewestEdge()) {
		if (_sendingLanding.active) {
			_sendingLanding.reached = true;
		}
		_visibleTopItem = nullptr;
	} else if (keepsBottomForSending()) {
		_visibleTopItem = nullptr;
	} else if (_items.empty()) {
		_visibleTopItem = nullptr;
		_visibleTopFromItem = _visibleTop;
	} else {
		_visibleTopItem = findItemByY(_visibleTop);
		_visibleTopFromItem = _visibleTop - itemTop(_visibleTopItem);
	}
}

bool ListWidget::displayScrollDate() const {
	return (_visibleTop <= height() - 2 * (_visibleBottom - _visibleTop));
}

void ListWidget::scrollDateCheck() {
	if (!_visibleTopItem) {
		_scrollDateLastItem = nullptr;
		_scrollDateLastItemTop = 0;
		scrollDateHide();
	} else if (_visibleTopItem != _scrollDateLastItem || _visibleTopFromItem != _scrollDateLastItemTop) {
		// Show scroll date only if it is not the initial onScroll() event (with empty _scrollDateLastItem).
		if (_scrollDateLastItem && !_scrollDateShown) {
			toggleScrollDateShown();
		}
		_scrollDateLastItem = _visibleTopItem;
		_scrollDateLastItemTop = _visibleTopFromItem;
		_scrollDateHideTimer.callOnce(st::historyScrollDateHideTimeout);
	}
}

void ListWidget::scrollDateCheckDownward() {
	const auto previousDay = _scrollDateLastItem
		? _scrollDateLastItem->dateTime().date()
		: QDate();
	const auto currentDay = _visibleTopItem
		? _visibleTopItem->dateTime().date()
		: QDate();
	const auto crossedDay = previousDay.isValid()
		&& currentDay.isValid()
		&& (previousDay != currentDay);
	_scrollDateLastItem = _visibleTopItem;
	_scrollDateLastItemTop = _visibleTopFromItem;
	if (crossedDay) {
		if (!_scrollDateShown) {
			toggleScrollDateShown();
		}
		_scrollDateAfterDayCrossing = true;
		_scrollDateHideTimer.callOnce(
			kScrollDateHideOnDayCrossingTimeout);
	} else if (!_scrollDateAfterDayCrossing) {
		scrollDateHideByTimer();
	}
}

void ListWidget::scrollDateHideByTimer() {
	_scrollDateHideTimer.cancel();
	_scrollDateAfterDayCrossing = false;
	if (!_scrollDateLink || ClickHandler::getPressed() != _scrollDateLink) {
		scrollDateHide();
	}
}

void ListWidget::scrollDateHide() {
	if (_scrollDateShown) {
		toggleScrollDateShown();
	}
}

void ListWidget::keepScrollDateForNow() {
	if (!_scrollDateShown
		&& _scrollDateLastItem
		&& _scrollDateOpacity.animating()) {
		toggleScrollDateShown();
	}
	_scrollDateHideTimer.callOnce(st::historyScrollDateHideTimeout);
}

void ListWidget::toggleScrollDateShown() {
	_scrollDateShown = !_scrollDateShown;
	auto from = _scrollDateShown ? 0. : 1.;
	auto to = _scrollDateShown ? 1. : 0.;
	_scrollDateOpacity.start([this] { repaintScrollDateCallback(); }, from, to, st::historyDateFadeDuration);
}

void ListWidget::repaintScrollDateCallback() {
	auto updateTop = _visibleTop;
	auto updateHeight = st::msgServiceMargin.top() + st::msgServicePadding.top() + st::msgServiceFont->height + st::msgServicePadding.bottom();
	if (_delegate->listShowForumThreadBars()) {
		updateHeight *= 2;
	}
	update(0, updateTop, width(), updateHeight);
}

auto ListWidget::collectSelectedItems() const -> SelectedItems {
	auto transformation = [&](const auto &item) {
		const auto &[itemId, selection] = item;
		auto result = SelectedItem(itemId);
		result.canDelete = selection.canDelete;
		result.canForward = selection.canForward;
		result.canSendNow = selection.canSendNow;
		result.canReschedule = selection.canReschedule;
		result.ephemeral = selection.ephemeral;
		return result;
	};
	auto items = SelectedItems();
	if (hasSelectedItems()) {
		items.reserve(_selected.size());
		std::transform(
			_selected.begin(),
			_selected.end(),
			std::back_inserter(items),
			transformation);
	}
	return items;
}

MessageIdsList ListWidget::collectSelectedIds() const {
	const auto selected = collectSelectedItems();
	return ranges::views::all(
		selected
	) | ranges::views::transform([](const SelectedItem &item) {
		return item.msgId;
	}) | ranges::to_vector;
}

void ListWidget::pushSelectedItems() {
	_delegate->listSelectionChanged(collectSelectedItems());
	Tgw::RefreshNativeCopy();
}

void ListWidget::removeItemSelection(
		const SelectedMap::const_iterator &i) {
	Expects(i != _selected.cend());

	_selected.erase(i);
	if (_selected.empty()) {
		update();
	}
	pushSelectedItems();
}

bool ListWidget::hasSelectedText() const {
	return (_selectedTextItem != nullptr) && !hasSelectedItems();
}

bool ListWidget::hasSelectedItems() const {
	return !_selected.empty();
}

bool ListWidget::wasSelectedText() const {
	return _wasSelectedText;
}

SelectionModeResult ListWidget::inSelectionMode() const {
	const auto now = hasSelectedItems()
		|| !_dragSelected.empty()
		|| _chooseForReportReason.has_value()
		|| (_mouseAction == MouseAction::Selecting && _lastInSelectionMode);
	if (_lastInSelectionMode != now) {
		_lastInSelectionMode = now;
		if (now && _overlayHost) {
			_overlayHost->hide();
		}
		if (_inSelectionModeAnimation.animating()) {
			const auto progress = !now
				? _inSelectionModeAnimation.value(0.)
				: 1. - _inSelectionModeAnimation.value(0.);
			_inSelectionModeAnimation.change(
				now ? 1. : 0.,
				st::universalDuration * (1. - progress));
		} else {
			_inSelectionModeAnimation.stop();
			_inSelectionModeAnimation.start(
				[this] {
					const_cast<ListWidget*>(this)->update(
						QRect(
							0,
							_visibleTop,
							width(),
							_visibleBottom - _visibleTop));
				},
				now ? 0. : 1.,
				now ? 1. : 0.,
				st::universalDuration);
		}
	}
	return { now, _inSelectionModeAnimation.value(now ? 1. : 0.) };
}

bool ListWidget::overSelectedItems() const {
	if (_overState.pointState == PointState::GroupPart) {
		return _overItemExact
			&& _selected.contains(_overItemExact->fullId());
	} else if (_overState.pointState == PointState::Inside) {
		return _overElement
			&& isSelectedAsGroup(_selected, _overElement->data());
	}
	return false;
}

bool ListWidget::isSelectedGroup(
		const SelectedMap &applyTo,
		not_null<const Data::Group*> group) const {
	for (const auto &other : group->items) {
		if (!applyTo.contains(other->fullId())) {
			return false;
		}
	}
	return true;
}

bool ListWidget::isSelectedAsGroup(
		const SelectedMap &applyTo,
		not_null<HistoryItem*> item) const {
	if (const auto group = session().data().groups().find(item)) {
		return isSelectedGroup(applyTo, group);
	}
	return applyTo.contains(item->fullId());
}

bool ListWidget::isGoodForSelection(
		SelectedMap &applyTo,
		not_null<HistoryItem*> item,
		int &totalCount) const {
	if (!_delegate->listIsItemGoodForSelection(item)) {
		return false;
	}
	if (!applyTo.contains(item->fullId())) {
		++totalCount;
	}
	return (totalCount <= MaxSelectedItems);
}

bool ListWidget::addToSelection(
		SelectedMap &applyTo,
		not_null<HistoryItem*> item) const {
	const auto itemId = item->fullId();
	auto [iterator, ok] = applyTo.try_emplace(
		itemId,
		SelectionData());
	if (!ok) {
		return false;
	}
	iterator->second.canDelete = item->canDelete() || item->isEphemeral();
	iterator->second.canForward = item->allowsForward();
	iterator->second.canSendNow = item->allowsSendNow();
	iterator->second.canReschedule = item->allowsReschedule();
	iterator->second.ephemeral = item->isEphemeral();
	return true;
}

bool ListWidget::removeFromSelection(
		SelectedMap &applyTo,
		FullMsgId itemId) const {
	return applyTo.remove(itemId);
}

void ListWidget::changeSelection(
		SelectedMap &applyTo,
		not_null<HistoryItem*> item,
		SelectAction action) const {
	const auto itemId = item->fullId();
	if (action == SelectAction::Invert) {
		action = applyTo.contains(itemId)
			? SelectAction::Deselect
			: SelectAction::Select;
	}
	if (action == SelectAction::Select) {
		auto already = int(applyTo.size());
		if (isGoodForSelection(applyTo, item, already)) {
			addToSelection(applyTo, item);
		}
	} else {
		removeFromSelection(applyTo, itemId);
	}
}

void ListWidget::changeSelectionAsGroup(
		SelectedMap &applyTo,
		not_null<HistoryItem*> item,
		SelectAction action) const {
	const auto group = session().data().groups().find(item);
	if (!group) {
		return changeSelection(applyTo, item, action);
	}
	if (action == SelectAction::Invert) {
		action = isSelectedAsGroup(applyTo, item)
			? SelectAction::Deselect
			: SelectAction::Select;
	}
	auto already = int(applyTo.size());
	const auto canSelect = [&] {
		for (const auto &other : group->items) {
			if (!isGoodForSelection(applyTo, other, already)) {
				return false;
			}
		}
		return true;
	}();
	if (action == SelectAction::Select && canSelect) {
		for (const auto &other : group->items) {
			addToSelection(applyTo, other);
		}
	} else {
		for (const auto &other : group->items) {
			removeFromSelection(applyTo, other->fullId());
		}
	}
}

bool ListWidget::isItemUnderPressSelected() const {
	return itemUnderPressSelection() != _selected.end();
}

auto ListWidget::itemUnderPressSelection() -> SelectedMap::iterator {
	return (_pressState.itemId
		&& _pressState.pointState != PointState::Outside)
		? _selected.find(_pressState.itemId)
		: _selected.end();
}

bool ListWidget::isInsideSelection(
		not_null<const Element*> view,
		not_null<HistoryItem*> exactItem,
		const MouseState &state) const {
	if (!_selected.empty()) {
		if (state.pointState == PointState::GroupPart) {
			return _selected.contains(exactItem->fullId());
		} else {
			return isSelectedAsGroup(_selected, view->data());
		}
	} else if (_selectedTextItem
		&& _selectedTextItem == view->data()
		&& state.pointState != PointState::Outside) {
		StateRequest stateRequest;
		stateRequest.flags |= Ui::Text::StateRequest::Flag::LookupSymbol;
		const auto dragState = view->textState(
			state.point,
			stateRequest);
		if (view->selectionContains(_selectedTextSelection, dragState)) {
			return true;
		}
	}
	return false;
}

auto ListWidget::itemUnderPressSelection() const
-> SelectedMap::const_iterator {
	return (_pressState.itemId
		&& _pressState.pointState != PointState::Outside)
		? _selected.find(_pressState.itemId)
		: _selected.end();
}

bool ListWidget::requiredToStartDragging(not_null<Element*> view) const {
	return (_mouseCursorState == CursorState::Date);
}

bool ListWidget::isPressInSelectedText(
		not_null<const Element*> view,
		TextState state) const {
	if (!hasSelectedText()
		|| !_selectedTextItem
		|| _selectedTextItem->fullId() != _pressState.itemId) {
		return false;
	}
	return view->selectionContains(_selectedTextSelection, state);
}

void ListWidget::cancelSelection() {
	const auto hadSelectedText = (_selectedTextItem != nullptr);
	clearSelected();
	clearTextSelection();
	if (hadSelectedText) {
		_delegate->listTextSelectionUpdated();
	}
}

void ListWidget::setChooseReportReason(Data::ReportInput reportInput) {
	_chooseForReportReason = std::move(reportInput);
}

void ListWidget::clearChooseReportReason() {
	_chooseForReportReason = std::nullopt;
}

void ListWidget::selectItem(not_null<HistoryItem*> item) {
	if (hasSelectRestriction()) {
		return;
	} else if ([[maybe_unused]] const auto view = viewForItem(item)) {
		clearTextSelection();
		changeSelection(
			_selected,
			item,
			SelectAction::Select);
		_accessibilitySelectionAnchor = nullptr;
		pushSelectedItems();
	}
}

void ListWidget::selectItemAsGroup(not_null<HistoryItem*> item) {
	if (hasSelectRestriction()) {
		return;
	} else if ([[maybe_unused]] const auto view = viewForItem(item)) {
		clearTextSelection();
		changeSelectionAsGroup(
			_selected,
			item,
			SelectAction::Select);
		_accessibilitySelectionAnchor = nullptr;
		pushSelectedItems();
		update();
	}
}

std::vector<not_null<HistoryItem*>> ListWidget::collectBetween(
		not_null<HistoryItem*> from,
		not_null<HistoryItem*> to,
		int max) const {
	const auto fromView = viewForItem(from);
	const auto toView = viewForItem(to);
	if (!fromView || !toView) {
		return {};
	}
	const auto fromIt = ranges::find(_items, not_null{ fromView });
	const auto toIt = ranges::find(_items, not_null{ toView });
	if (fromIt == end(_items) || toIt == end(_items) || toIt <= fromIt) {
		return {};
	}
	auto result = std::vector<not_null<HistoryItem*>>();
	result.reserve(max);
	result.push_back(from);
	result.push_back(to);
	for (auto i = fromIt + 1; i != toIt; ++i) {
		if (int(result.size()) > max) {
			return {};
		}
		const auto item = (*i)->data();
		if (_delegate->listIsItemGoodForSelection(item)) {
			result.push_back(item);
		}
	}
	if (int(result.size()) > max) {
		return {};
	}
	return result;
}

std::vector<not_null<HistoryItem*>> ListWidget::selectionUpTo(
		not_null<HistoryItem*> item) const {
	if (_selected.empty()) {
		return {};
	}
	const auto group = session().data().groups().find(item);
	const auto toItem = group ? group->items.front() : item;
	auto nearestItem = (HistoryItem*)nullptr;
	auto topToBottom = false;
	auto minDiff = int64(0);
	for (const auto &entry : _selected) {
		const auto selected = session().data().message(entry.first);
		if (!selected) {
			continue;
		}
		const auto diff = entry.first.msg.bare - toItem->fullId().msg.bare;
		if (!nearestItem || std::abs(diff) < minDiff) {
			nearestItem = selected;
			minDiff = std::abs(diff);
			topToBottom = (diff < 0);
		}
	}
	if (!nearestItem) {
		return {};
	}
	const auto startItem = topToBottom ? nearestItem : toItem.get();
	const auto endItem = topToBottom ? toItem.get() : nearestItem;
	const auto left = MaxSelectedItems
		- int(_selected.size())
		+ (topToBottom ? 0 : 1);
	return collectBetween(startItem, endItem, left);
}

bool ListWidget::canSelectItemsUpTo(not_null<HistoryItem*> item) const {
	return !hasSelectRestriction() && !selectionUpTo(item).empty();
}

void ListWidget::selectItemsUpTo(not_null<HistoryItem*> item) {
	if (hasSelectRestriction()) {
		return;
	}
	const auto list = selectionUpTo(item);
	if (list.empty()) {
		return;
	}
	clearTextSelection();
	for (const auto &i : list) {
		changeSelectionAsGroup(_selected, i, SelectAction::Select);
	}
	pushSelectedItems();
	update();
}

void ListWidget::showEditCaptionUploadLayer(not_null<HistoryItem*> item) {
	if (const auto view = viewForItem(item)) {
		if (item->isUploading()) {
			controller()->show(Box(Ui::EditCaptionBox, view));
		}
	}
}

void ListWidget::clearSelected() {
	if (_selected.empty()) {
		return;
	}
	_accessibilitySelectionAnchor = nullptr;
	if (hasSelectedText()) {
		repaintItem(_selected.begin()->first);
		_selected.clear();
	} else {
		_selected.clear();
		pushSelectedItems();
		update();
	}
}

void ListWidget::clearTextSelection() {
	if (_selectedTextItem) {
		if (const auto view = viewForItem(_selectedTextItem)) {
			repaintItem(view);
		}
		_selectedTextItem = nullptr;
		_selectedTextSelection = MessageSelection();
		_selectedText = TextForMimeData();
		Tgw::RefreshNativeCopy();
	}
	_widgetSelection->clear();
}

void ListWidget::setTextSelection(
		not_null<Element*> view,
		MessageSelection selection) {
	if (!selection.empty()) {
		ClickHandler::unpressed();
	}
	clearSelected();
	const auto item = view->data();
	if (_selectedTextItem != item) {
		clearTextSelection();
		_selectedTextItem = view->data();
	}
	_selectedTextSelection = selection;
	_selectedText = !selection.empty()
		? view->selectedText(selection)
		: TextForMimeData();
	repaintItem(view);
	Tgw::RefreshNativeCopy();
	if (!_wasSelectedText && !_selectedText.empty()) {
		_wasSelectedText = true;
		setFocus();
	}
}

std::optional<int> ListWidget::skippedAtTop() const {
	return _inverted ? _slice.skippedAfter : _slice.skippedBefore;
}

std::optional<int> ListWidget::skippedAtBottom() const {
	return _inverted ? _slice.skippedBefore : _slice.skippedAfter;
}

bool ListWidget::loadedAtTopKnown() const {
	return !!skippedAtTop();
}

bool ListWidget::loadedAtTop() const {
	return skippedAtTop() == 0;
}

bool ListWidget::loadedAtBottomKnown() const {
	return !!skippedAtBottom();
}

bool ListWidget::loadedAtBottom() const {
	return skippedAtBottom() == 0;
}

bool ListWidget::isEmpty() const {
	return loadedAtTop()
		&& loadedAtBottom()
		&& (_itemsHeight + _itemsRevealHeight == 0);
}

bool ListWidget::hasCopyRestriction(HistoryItem *item) const {
	return _delegate->listCopyRestrictionType(item)
		!= CopyRestrictionType::None;
}

bool ListWidget::hasCopyMediaRestriction(not_null<HistoryItem*> item) const {
	return _delegate->listCopyMediaRestrictionType(item)
		!= CopyRestrictionType::None;
}

bool ListWidget::showCopyRestriction(HistoryItem *item) {
	return Tgw::ShowCopyRestriction(
		_delegate->listCopyRestrictionType(item),
		[=] { return _delegate->listUiShow(); });
}

bool ListWidget::showCopyMediaRestriction(not_null<HistoryItem*> item) {
	const auto type = _delegate->listCopyMediaRestrictionType(item);
	if (type == CopyRestrictionType::None) {
		return false;
	}
	_delegate->listUiShow()->showToast((type == CopyRestrictionType::Channel)
		? tr::lng_error_nocopy_channel(tr::now)
		: (type == CopyRestrictionType::User)
		? tr::lng_error_nocopy_user(tr::now)
		: tr::lng_error_nocopy_group(tr::now));
	return true;
}

bool ListWidget::hasCopyRestrictionForSelected() const {
	if (hasCopyRestriction()) {
		return true;
	}
	if (_selected.empty()) {
		if ((_selectedTextItem && _selectedTextItem->forbidsForward())
			|| _widgetSelection->copyRestricted()) {
			return true;
		}
	}
	for (const auto &[itemId, selection] : _selected) {
		if (const auto item = session().data().message(itemId)) {
			if (item->forbidsForward()) {
				return true;
			}
		}
	}
	return false;
}

bool ListWidget::showCopyRestrictionForSelected() {
	if (_selected.empty()) {
		if ((_selectedTextItem && showCopyRestriction(_selectedTextItem))
			|| Tgw::ListSelection::ShowRestriction(this)) {
			return true;
		}
	}
	for (const auto &[itemId, selection] : _selected) {
		if (showCopyRestriction(session().data().message(itemId))) {
			return true;
		}
	}
	return false;
}

bool ListWidget::hasSelectRestriction() const {
	return session().frozen()
		|| (_delegate->listSelectRestrictionType()
			!= CopyRestrictionType::None);
}

Element *ListWidget::lookupItemByY(int y) const {
	return strictFindItemByY(y);
}

not_null<HistoryItem*> ListWidget::lookupItemByPoint(
		QPoint point,
		not_null<Element*> view) const {
	return LookupItemByPoint(view, mapPointToItem(point, view));
}

bool ListWidget::canConsumeHorizontalScroll(QPoint position, int delta) const {
	const auto view = lookupItemByY(position.y());
	return view
		&& view->canConsumeHorizontalScroll(
			mapPointToItem(position, view),
			delta);
}

bool ListWidget::hasVisibleSimilarChannels() const {
	const auto from = std::lower_bound(
		begin(_items),
		end(_items),
		_visibleTop,
		[this](auto &elem, int top) {
			return this->itemTop(elem) + elem->height() <= top;
		});
	for (auto i = from; i != end(_items); ++i) {
		if (itemTop(*i) >= _visibleBottom) {
			break;
		} else if ((*i)->data()->showSimilarChannels()) {
			return true;
		}
	}
	return false;
}

bool ListWidget::consumeScrollAction(
		QPoint delta,
		Qt::ScrollPhase phase,
		std::optional<QPoint> globalPosition) {
	const auto horizontal = (std::abs(delta.x()) > std::abs(delta.y()));
	if ((phase == Qt::NoScrollPhase) && !horizontal) {
		return false;
	}
	const auto position = mapFromGlobal(
		globalPosition.value_or(_mousePosition));
	const auto view = lookupItemByY(position.y());
	return view
		&& view->consumeHorizontalScroll(
			mapPointToItem(position, view),
			delta.x(),
			phase);
}

auto ListWidget::findViewForPinnedTracking(int top) const
-> std::pair<Element*, int> {
	const auto findScrollTopItem = [&](int top)
	-> std::vector<not_null<Element*>>::const_iterator {
		if (!width() || _items.empty()) {
			return end(_items);
		}
		const auto first = ranges::lower_bound(
			_items,
			top,
			std::less<>(),
			&Element::y);
		if (first == end(_items) || (*first)->y() > top) {
			// 'top' may be above the first item, then lower_bound()
			// returns begin() and 'first - 1' would read _items[-1].
			return (first == begin(_items)) ? first : (first - 1);
		}
		return first;
	};
	const auto findView = [&](int top)
	-> std::pair<std::vector<not_null<Element*>>::const_iterator, int> {
		if (const auto i = findScrollTopItem(top); i != end(_items)) {
			return { i, top - (*i)->y() };
		}
		return { end(_items), 0 };
	};
	auto [view, offset] = findView(top - _itemsTop);
	while (view != end(_items) && !(*view)->data()->isRegular()) {
		offset -= (*view)->height();
		++view;
	}
	return { (view != end(_items)) ? view->get() : nullptr, offset };
}

int ListWidget::itemMinimalHeight() const {
	return st::msgMarginTopAttached
		+ st::msgPhotoSize
		+ st::msgMargin.bottom();
}

void ListWidget::checkMoveToOtherViewer() {
	auto visibleHeight = (_visibleBottom - _visibleTop);
	if (width() <= 0
		|| visibleHeight <= 0
		|| _items.empty()
		|| _aroundIndex < 0
		|| _scrollTopState.item) {
		return;
	}

	const auto kept = keepsPosition() ? keptView() : nullptr;
	const auto keptAt = kept
		? ranges::find(_items, not_null{ kept })
		: end(_items);
	const auto keptIndex = (keptAt != end(_items))
		? int(keptAt - begin(_items))
		: -1;
	auto topItemIndex = (keptIndex >= 0)
		? keptIndex
		: findItemIndexByY(_visibleTop);
	auto bottomItemIndex = (keptIndex >= 0)
		? keptIndex
		: findItemIndexByY(_visibleBottom);
	auto preloadedHeight = kPreloadedScreensCountFull * visibleHeight;
	auto preloadedCount = preloadedHeight / _itemAverageHeight;
	auto preloadIdsLimitMin = (preloadedCount / 2) + 1;
	auto preloadIdsLimit = preloadIdsLimitMin
		+ (visibleHeight / _itemAverageHeight);

	auto preloadBefore = kPreloadIfLessThanScreens * visibleHeight;
	auto preloadTop = (_visibleTop < preloadBefore);
	auto topLoaded = loadedAtTop();
	auto preloadBottom = (height() - _visibleBottom < preloadBefore);
	auto bottomLoaded = loadedAtBottom();

	auto minScreenDelta = kPreloadedScreensCount
		- kPreloadIfLessThanScreens;
	auto minUniversalIdDelta = (minScreenDelta * visibleHeight)
		/ _itemAverageHeight;
	const auto preloadAroundMessage = [&](int index, bool reachedEdge) {
		Expects(index >= 0 && index < _items.size());

		auto preloadRequired = false;
		auto itemPosition = _items[index]->data()->position();

		if (!preloadRequired) {
			preloadRequired = (_idsLimit < preloadIdsLimitMin);
		}
		if (!preloadRequired) {
			Assert(_aroundIndex >= 0);
			auto delta = std::abs(index - _aroundIndex);
			preloadRequired = (delta >= minUniversalIdDelta) || reachedEdge;
		}
		if (preloadRequired) {
			_idsLimit = preloadIdsLimit;
			_aroundPosition = itemPosition;
			_aroundIndex = index;
			refreshViewer();
		}
	};

	const auto findGoodAbove = [&](int index) {
		Expects(index >= 0 && index < _items.size());

		for (; index != _items.size(); ++index) {
			if (_delegate->listIsGoodForAroundPosition(_items[index])) {
				return index;
			}
		}
		return -1;
	};
	const auto findGoodBelow = [&](int index) {
		Expects(index >= 0 && index < _items.size());

		for (++index; index != 0;) {
			if (_delegate->listIsGoodForAroundPosition(_items[--index])) {
				return index;
			}
		}
		return -1;
	};
	const auto atBottom = (bottomItemIndex == int(_items.size()) - 1);
	const auto advanceBottom = atBottom
		&& !bottomLoaded
		&& (topItemIndex > 0);
	if (preloadTop && !topLoaded && !advanceBottom) {
		const auto goodAboveIndex = findGoodAbove(topItemIndex);
		const auto goodIndex = (goodAboveIndex >= 0)
			? goodAboveIndex
			: findGoodBelow(topItemIndex);
		if (goodIndex >= 0) {
			preloadAroundMessage(
				goodIndex,
				(topItemIndex == 0) && (goodIndex < _aroundIndex));
		}
	} else if (preloadBottom && !bottomLoaded) {
		const auto goodBelowIndex = findGoodBelow(bottomItemIndex);
		const auto goodIndex = (goodBelowIndex >= 0)
			? goodBelowIndex
			: findGoodAbove(bottomItemIndex);
		if (goodIndex >= 0) {
			preloadAroundMessage(
				goodIndex,
				atBottom && (goodIndex > _aroundIndex));
		}
	} else if (preloadBottom) {
		keepRoomAtTheEnd(preloadIdsLimit);
	}
}

QString ListWidget::tooltipText() const {
	const auto item = (_overElement && _mouseAction == MouseAction::None)
		? _overElement->data().get()
		: nullptr;
	if (_mouseCursorState == CursorState::Date && item) {
		return HistoryView::DateTooltipText(_overElement);
	} else if (_mouseCursorState == CursorState::Forwarded && item) {
		if (const auto forwarded = item->Get<HistoryMessageForwarded>()) {
			return forwarded->text.toString();
		}
	}
	if (const auto link = ClickHandler::getActive()) {
		const auto count = Reactions::ReactionCountOfLink(
			_overItemExact ? _overItemExact : item,
			link);
		if (count.count && count.shortened) {
			return Lang::FormatCountDecimal(count.count);
		}
		if (const auto text = link->tooltip(); !text.isEmpty()) {
			return text;
		}
	}
	if (const auto view = _overElement;
		view && _mouseAction == MouseAction::None) {
		if (_mouseCursorState == CursorState::FromPhoto) {
			if (const auto from = view->data()->displayFrom()) {
				return from->name();
			}
		}
		auto request = StateRequest();
		request.flags |= Ui::Text::StateRequest::Flag::LookupCustomTooltip;
		return view->textState(_overState.point, request).customTooltipText;
	}
	return QString();
}

QPoint ListWidget::tooltipPos() const {
	return _mousePosition;
}

bool ListWidget::tooltipWindowActive() const {
	return Ui::AppInFocus() && Ui::InFocusChain(window());
}

Context ListWidget::elementContext() {
	return _delegate->listContext();
}

bool ListWidget::elementUnderCursor(
		not_null<const HistoryView::Element*> view) {
	return (_overElement == view);
}

SelectionModeResult ListWidget::elementInSelectionMode(
		const HistoryView::Element *view) {
	if (view && !_delegate->listIsItemGoodForSelection(view->data())) {
		return {};
	}
	return inSelectionMode();
}

QRect ListWidget::elementViewport(not_null<const Element*> view) {
	return QRect(
		0,
		_visibleTop - itemTop(view),
		width(),
		_visibleBottom - _visibleTop);
}

bool ListWidget::elementIntersectsRange(
		not_null<const Element*> view,
		int from,
		int till) {
	Expects(view->delegate() == this);

	const auto top = itemTop(view);
	const auto bottom = top + view->height();
	return (top < till && bottom > from);
}

void ListWidget::elementStartStickerLoop(not_null<const Element*> view) {
}

void ListWidget::elementShowPollResults(
		not_null<PollData*> poll,
		FullMsgId context) {
	_delegate->listShowPollResults(poll, context);
}

ElementOverlayHost &ListWidget::ensureOverlayHost() {
	if (!_overlayHost) {
		_overlayHost = std::make_unique<ElementOverlayHost>(
			this,
			[=](not_null<const Element*> view) {
				return itemTop(view);
			});
		_overlayHost->setHiddenCallback([=] {
			_delegate->listWindowSetInnerFocus();
		});
	}
	return *_overlayHost;
}

void ListWidget::elementShowAddPollOption(
		not_null<Element*> view,
		not_null<PollData*> poll,
		FullMsgId context,
		QRect optionRect) {
	const auto window = controllerOrNull();
	if (!window) {
		return;
	}
	ShowAddPollOptionOverlay(
		ensureOverlayHost(),
		this,
		view,
		poll,
		context,
		window,
		_delegate->listChatStyle());
}

void ListWidget::elementSubmitAddPollOption(FullMsgId context) {
	if (_overlayHost) {
		_overlayHost->triggerSubmit(context);
	}
}

void ListWidget::hideElementOverlay() {
	if (_overlayHost) {
		_overlayHost->hide();
	}
}

void ListWidget::elementOpenPhoto(
		not_null<PhotoData*> photo,
		FullMsgId context) {
	_delegate->listOpenPhoto(photo, context);
}

void ListWidget::elementOpenDocument(
		not_null<DocumentData*> document,
		FullMsgId context,
		bool showInMediaView) {
	_delegate->listOpenDocument(document, context, showInMediaView);
}

bool ListWidget::elementScrollToLocalY(
		not_null<const Element*> view,
		int localTop) {
	const auto currentScrollTop = _visibleTop;
	const auto currentScrollHeight = (_visibleBottom - _visibleTop);
	const auto wanted = std::max(
		std::min(itemTop(view) + localTop, height() - currentScrollHeight),
		0);
	if (wanted == currentScrollTop) {
		return true;
	}
	_explicitNavigations.fire(view->data()->fullId());
	computeScrollTo(wanted, view->data()->position(), anim::type::normal);
	return true;
}

void ListWidget::elementCancelUpload(const FullMsgId &context) {
	if (const auto item = session().data().message(context)) {
		_delegate->listCancelUploadLayer(item);
	}
}

void ListWidget::elementShowTooltip(
		const TextWithEntities &text,
		Fn<void()> hiddenCallback) {
	// Under the parent is supposed to be a scroll widget.
	_topToast.show(parentWidget(), &session(), text, hiddenCallback);
}

void ListWidget::elementShowHiddenSenderTooltip(
		FullMsgId itemId,
		const TextWithEntities &text) {
	const auto scroll = _delegate->listScrollArea();
	if (!scroll) {
		return;
	}
	auto area = QRect();
	if (const auto view = viewForItem(itemId)) {
		if (const auto tooltip = view->Get<HiddenSenderTooltip>()) {
			const auto local = tooltip->linkRect;
			if (!local.isEmpty()) {
				area = QRect(
					mapToGlobal(QPoint(local.x(), itemTop(view) + local.y())),
					local.size());
			}
		}
	}
	_hiddenSenderTooltip.show(scroll, scroll->scrolls(), area, text);
}

bool ListWidget::elementAnimationsPaused() {
	return _delegate->listAnimationsPaused();
}

bool ListWidget::elementHideReply(not_null<const Element*> view) {
	return _delegate->listElementHideReply(view);
}

bool ListWidget::elementShownUnread(not_null<const Element*> view) {
	return _delegate->listElementShownUnread(view);
}

void ListWidget::elementSendBotCommand(
		const QString &command,
		const FullMsgId &context) {
	_delegate->listSendBotCommand(command, context);
}

void ListWidget::elementSearchInList(
		const QString &query,
		const FullMsgId &context) {
	_delegate->listSearch(query, context);
}

void ListWidget::elementHandleViaClick(not_null<UserData*> bot) {
	_delegate->listHandleViaClick(bot);
}

ElementChatMode ListWidget::elementChatMode() {
	return _overrideChatMode.value_or(_isChatWide
		? ElementChatMode::Wide
		: ElementChatMode::Default);
}

not_null<Ui::PathShiftGradient*> ListWidget::elementPathShiftGradient() {
	return _pathGradient.get();
}

void ListWidget::elementReplyTo(const FullReplyTo &to) {
	replyToMessageRequestNotify(to, base::IsCtrlPressed());
}

void ListWidget::elementStartInteraction(not_null<const Element*> view) {
	if (const auto window = controllerOrNull()) {
		window->emojiInteractions().startOutgoing(view);
	}
}

void ListWidget::elementStartPremium(
		not_null<const Element*> view,
		Element *replacing) {
	const auto already = !_emojiInteractions->playPremiumEffect(
		view,
		replacing);
	if (already) {
		showPremiumStickerTooltip(view);
	}
}

void ListWidget::elementCancelPremium(not_null<const Element*> view) {
	_emojiInteractions->cancelPremiumEffect(view);
}

void ListWidget::elementStartEffect(
		not_null<const Element*> view,
		Element *replacing) {
	_emojiInteractions->playEffect(view);
}

QString ListWidget::elementAuthorRank(not_null<const Element*> view) {
	return _delegate->listElementAuthorRank(view);
}

bool ListWidget::elementHideTopicButton(not_null<const Element*> view) {
	return _delegate->listElementHideTopicButton(view);
}

GramReadLine *ListWidget::elementGramReadLine() {
	if (!_gramReadLine) {
		_gramReadLine = std::make_unique<GramReadLine>([=] {
			update();
		});
	}
	return _gramReadLine.get();
}

Api::ReadMetricTag ListWidget::elementReadMetricTag(
		not_null<HistoryItem*> item) {
	return _delegate->listReadMetricTag(item);
}

void ListWidget::saveState(not_null<ListMemento*> memento) {
	memento->setAroundPosition(_aroundPosition);
	const auto state = countScrollState();
	memento->setIdsLimit(state.item ? _idsLimit : 0);
	memento->setScrollTopState(state);
}

void ListWidget::restoreState(not_null<ListMemento*> memento) {
	clearKeptPosition();
	_aroundPosition = memento->aroundPosition();
	_aroundIndex = -1;
	if (const auto limit = memento->idsLimit()) {
		_idsLimit = limit;
	}
	_scrollTopState = memento->scrollTopState();
	refreshViewer();
}

void ListWidget::updateItemsGeometry() {
	invalidateAccessibleElements();
	refreshAttachmentsFromTill(refreshFirstShown(), int(_items.size()));
}

int ListWidget::refreshFirstShown() {
	const auto count = int(_items.size());
	const auto showBars = _delegate->listShowForumThreadBars();
	for (auto i = 0; i != count; ++i) {
		const auto view = _items[i].get();
		if (view->isHidden()) {
			view->refreshForumThreadBar(nullptr, showBars);
			view->setDisplayDate(false);
		} else {
			view->setDisplayDate(!HidesDates(_context));
			view->setAttachToPrevious(false);
			return i;
		}
	}
	return count;
}

void ListWidget::updateSize() {
	resizeToWidth(width(), _minHeight);
	updateVisibleTopItem();
	_resizePending = false;
}

void ListWidget::resizeToWidth(int newWidth, int minHeight) {
	if (width() != newWidth && _overlayHost) {
		_overlayHost->hide();
	}
	const auto snapshot = Tgw::ListScroll::Capture(this);
	_minHeight = minHeight;
	// Scroll clamps caused by our own resize do not release a kept position.
	const auto ownScroll = std::exchange(_ownScroll, true);
	RpWidget::resizeToWidth(newWidth);
	Tgw::ListScroll::Keep(this, snapshot);
	_ownScroll = ownScroll;
	restoreScrollPosition();
	if (_thanosController) {
		_thanosController->pinScroll();
	}
}

void ListWidget::shiftScrollBaseline(int delta) {
	if (_thanosController) {
		_thanosController->shiftScrollBaseline(delta);
	}
}

void ListWidget::liftItemReveal(not_null<HistoryItem*> item, int lift) {
	const auto view = viewForItem(item);
	const auto i = _itemRevealAnimations.find(view);
	const auto hold = !view
		&& !_inverted
		&& !Ui::TooWideForTextSending(elementChatMode(), width(), item);
	const auto lifted = Ui::LiftItemReveal(
		(i != end(_itemRevealAnimations)) ? &i->second : nullptr,
		hold ? &_itemRevealLift : nullptr,
		item,
		lift);
	if (lifted) {
		revealItemsCallback();
	}
}

void ListWidget::armSendingLanding(not_null<HistoryItem*> item) {
	if (_inverted) {
		return;
	} else if (!_sendingLanding.active) {
		_sendingLanding.active = true;
		_sendingLanding.reached = false;
	}
	if (_touchScrollState == Ui::TouchScrollState::Auto) {
		// A fling from before the send must not carry the list away.
		_touchScrollState = Ui::TouchScrollState::Manual;
		_touchScrollTimer.cancel();
		touchResetSpeed();
	}
	if (_itemsKnownTillEnd && atNewestEdge()) {
		_sendingLanding.reached = true;
	}
	extendSendingLanding(kSendingLandingArmTimeout);
	if (viewForItem(item)) {
		_sendingLanding.landed.emplace(item);
		landInsertedSending();
	} else {
		_sendingLanding.pending.emplace(item);
		if (_itemsKnownTillEnd && !_sendingLanding.reached) {
			// Also replaces a slower scroll started before the message.
			scrollToBottomForSending();
		}
	}
	crl::on_main(this, [=] {
		if (_sendingLanding.active) {
			checkMoveToOtherViewer();
		}
	});
}

void ListWidget::sendingLandingUserScroll() {
	// Only a scroll after the message is in the list wins over landing.
	if (!_sendingLanding.active || !_sendingLanding.pending.empty()) {
		return;
	} else if (scrollingToBottom()) {
		_scrollToAnimation.stop();
	}
	cancelSendingLanding();
}

bool ListWidget::sendingLandingAtBottom() const {
	return (_sendingLanding.active && _sendingLanding.reached)
		|| scrollingToBottom();
}

bool ListWidget::processSendingLandingWheel(not_null<QWheelEvent*> e) {
	if (!_sendingLanding.active) {
		return false;
	} else if (e->phase() == Qt::ScrollMomentum) {
		// The rest of a gesture started before the message was sent.
		return true;
	} else if (e->angleDelta().y() || e->pixelDelta().y()) {
		sendingLandingUserScroll();
	}
	return false;
}

bool ListWidget::keepsBottomForSending() const {
	return _sendingLanding.active
		&& _sendingLanding.reached
		&& _itemsKnownTillEnd
		&& !_scrollToAnimation.animating();
}

void ListWidget::extendSendingLanding(crl::time duration) {
	const auto now = crl::now();
	accumulate_max(
		_sendingLanding.till,
		now + duration * anim::SlowMultiplier());
	_sendingLandingTimer.callOnce(_sendingLanding.till - now);
}

void ListWidget::checkSendingLanding() {
	if (!_sendingLanding.active) {
		return;
	}
	const auto now = crl::now();
	if (now < _sendingLanding.till) {
		_sendingLandingTimer.callOnce(_sendingLanding.till - now);
		return;
	}
	_sendingLanding.pending.clear();
	if (!_itemRevealAnimations.empty() || scrollingToBottom()) {
		_sendingLandingTimer.callOnce(kSendingLandingCheckDelay);
		return;
	}
	cancelSendingLanding();
}

void ListWidget::cancelSendingLanding() {
	if (!_sendingLanding.active) {
		return;
	}
	_sendingLanding = SendingLanding();
	_sendingLandingTimer.cancel();
	updateVisibleTopItem();
}

void ListWidget::landInsertedSending() {
	extendSendingLanding(kSendingLandingSettleTimeout);
	if (!_itemsKnownTillEnd) {
		// Refreshing the viewer from inside its own slice is not safe.
		crl::on_main(this, [=] {
			if (_sendingLanding.active
				&& !_itemsKnownTillEnd
				&& (!_refreshingViewer
					|| _aroundPosition != Data::MaxMessagePosition)) {
				showAtPosition(Data::MaxMessagePosition, {});
			}
		});
	} else if (scrollingToBottom()) {
		return;
	} else if (atNewestEdge() || _sendingLanding.reached) {
		_sendingLanding.reached = true;
		updateVisibleTopItem();
		restoreScrollPosition();
	} else {
		scrollToBottomForSending();
	}
}

void ListWidget::scrollToBottomForSending() {
	// Finish no later than the flight from the field, which follows the item.
	if (const auto top = scrollTopForPosition(Data::MaxMessagePosition)) {
		computeScrollTo(
			*top,
			Data::MaxMessagePosition,
			anim::type::normal,
			nullptr,
			st::itemRevealDuration);
	}
}

void ListWidget::keepRoomAtTheEnd(int idsLimit) {
	// A full window drops new messages after its around message, so near
	// the end keep it around the newest one, leaving room for new ones.
	if (_inverted
		|| !_itemsKnownTillEnd
		|| _refreshingViewer
		|| _aroundIndex < 0
		|| _items.empty()
		|| (int(_items.size()) - 1 - _aroundIndex) <= _idsLimit / 2) {
		return;
	}
	for (auto index = int(_items.size()); index != 0;) {
		if (_delegate->listIsGoodForAroundPosition(_items[--index])) {
			if (index != _aroundIndex) {
				accumulate_max(_idsLimit, idsLimit);
				_aroundPosition = _items[index]->data()->position();
				_aroundIndex = index;
				refreshViewer();
			}
			return;
		}
	}
}

void ListWidget::startItemRevealAnimations() {
	for (const auto &view : base::take(_itemRevealPending)) {
		if (const auto height = view->height()) {
			const auto reveal = startMessageSendingAnimation(view->data());
			if (!_itemRevealAnimations.contains(view)) {
				auto &animation = _itemRevealAnimations[view];
				_itemsRevealHeight += Ui::StartItemReveal(
					animation,
					height,
					reveal ? reveal->height : nullptr,
					&_itemRevealLift,
					view->data());
				animation.animation.start(
					[=] { revealItemsCallback(); },
					0.,
					1.,
					reveal ? reveal->duration : st::itemRevealDuration,
					reveal ? anim::linear : anim::easeOutQuint);
				if (view->data()->out()) {
					_delegate->listChatTheme()->rotateComplexGradientBackground();
				}
			}
		}
	}
}

auto ListWidget::startMessageSendingAnimation(
		not_null<HistoryItem*> item,
		bool textFlightOnly)
-> std::optional<Ui::MessageSendingReveal> {
	if (Ui::TooWideForTextSending(elementChatMode(), width(), item)) {
		if (const auto sending = _delegate->listSendingAnimation()) {
			sending->dropPendingSnapshot(item);
		}
		return std::nullopt;
	}
	const auto sendingAnimation = _delegate->listSendingAnimation();
	if (!sendingAnimation || !sendingAnimation->checkExpectedType(item)) {
		return std::nullopt;
	}

	auto changes = rpl::merge(
		session().data().newItemAdded() | rpl::to_empty,
		geometryValue() | rpl::to_empty);
	const auto globalTopLeft = [=](bool live) -> std::optional<QPoint> {
		const auto view = viewForItem(item);
		if (!view) {
			return std::nullopt;
		}
		const auto additional = (!live && !_visibleTop) ? view->height() : 0;
		return mapToGlobal(QPoint(0, itemTop(view) - additional));
	};

	return sendingAnimation->startAnimation({
		.globalTopLeft = globalTopLeft,
		.changes = std::move(changes),
		.revealChanges = _itemsRevealHeightChanges.events(),
		.view = [=] { return viewForItem(item); },
		.paintContext = [=] { return preparePaintContext({}); },
	}, textFlightOnly);
}

void ListWidget::showPremiumStickerTooltip(
		not_null<const HistoryView::Element*> view) {
	if (const auto media = view->data()->media()) {
		if (const auto document = media->document()) {
			_delegate->listShowPremiumToast(document);
		}
	}
}

void ListWidget::revealItemsCallback() {
	auto revealHeight = _itemRevealLift.revealHeight();
	for (auto i = begin(_itemRevealAnimations)
		; i != end(_itemRevealAnimations);) {
		if (!i->second.animation.animating()) {
			i = _itemRevealAnimations.erase(i);
		} else {
			revealHeight += i->second.current();
			++i;
		}
	}
	if (_itemsRevealHeight != revealHeight) {
		updateVisibleTopItem();
		if (_visibleTopItem) {
			// We're not at the bottom.
			revealHeight = 0;
			_itemRevealAnimations.clear();
			_itemRevealLift = {};
		}
		const auto old = std::exchange(_itemsRevealHeight, revealHeight);
		const auto delta = old - _itemsRevealHeight;
		_itemsHeight += delta;
		setItemsTop(countItemsTop());
		const auto collapseGapTotal = collapseGapsTotal();
		const auto wasHeight = height();
		const auto nowHeight = _itemsTop
			+ _itemsHeight
			+ collapseGapTotal
			+ countBottomPadding();
		if (wasHeight != nowHeight) {
			resize(width(), nowHeight);
		}
		update();
		restoreScrollPosition();
		updateVisibleTopItem();

		if (!_itemsRevealHeight) {
			mouseActionUpdate(QCursor::pos());
		}
		_itemsRevealHeightChanges.fire({});
	}
}

int ListWidget::resizeGetHeight(int newWidth) {
	update();

	const auto resizeAllItems = (_itemsWidth != newWidth);
	auto newHeight = 0;
	for (const auto &view : _items) {
		view->setY(newHeight);
		if (view->pendingResize() || resizeAllItems) {
			newHeight += view->resizeGetHeight(newWidth);
		} else {
			newHeight += view->height();
		}
	}
	if (newHeight > 0) {
		_itemAverageHeight = std::max(
			itemMinimalHeight(),
			newHeight / int(_items.size()));
	}
	startItemRevealAnimations();
	_itemsWidth = newWidth;
	_itemsHeight = newHeight - _itemsRevealHeight;
	if (_itemsKnownTillEnd
		&& !_items.empty()
		&& _delegate->listShowForumThreadBars()) {
		BotThreadButton::Refresh(
			_botThreadButton,
			this,
			controller(),
			_items.back()->data());
	} else {
		_botThreadButton = nullptr;
	}
	if (_thanosController) {
		_thanosController->flushRemovals(_itemsHeight);
	}
	const auto collapseGapTotal = collapseGapsTotal();
	const auto about = aboutView();
	if (about && about->view()) {
		about->height = about->view()->resizeGetHeight(newWidth);
	} else if (about) {
		about->top = about->height = 0;
	}
	setItemsTop(countItemsTop());
	if (_emptyInfo) {
		_emptyInfo->setVisible(isEmpty());
	}
	return _itemsTop
		+ _itemsHeight
		+ collapseGapTotal
		+ countBottomPadding();
}

void ListWidget::restoreScrollPosition() {
	if (applyKeptPosition()) {
		return;
	}
	auto newVisibleTop = _visibleTopItem
		? (itemTop(_visibleTopItem) + _visibleTopFromItem)
		: _inverted
		? 0
		: ScrollMax;
	_delegate->listScrollTo(newVisibleTop);
}

auto ListWidget::computeRenderSelection(
		not_null<const SelectedMap*> selected,
		not_null<const Element*> view) const -> RenderSelectionState {
	auto result = RenderSelectionState();
	const auto itemSelection = [&](not_null<HistoryItem*> item) {
		return selected->contains(item->fullId());
	};
	const auto item = view->data();
	if (const auto group = session().data().groups().find(item)) {
		if (group->items.front() != item) {
			return result;
		}
		result.selection = TextSelection();
		auto allFullSelected = true;
		const auto count = int(group->items.size());
		for (auto i = 0; i != count; ++i) {
			if (itemSelection(group->items[i])) {
				result.selection = AddGroupItemSelection(result.selection, i);
			} else {
				allFullSelected = false;
			}
		}
		if (allFullSelected) {
			result.selection = FullSelection;
			result.fullMessageSelected = true;
		}
		return result;
	}
	if (itemSelection(item)) {
		result.selection = FullSelection;
		result.fullMessageSelected = true;
	}
	return result;
}

auto ListWidget::itemRenderSelection(
		not_null<const Element*> view) const -> RenderSelectionState {
	auto result = RenderSelectionState();
	if (!_dragSelected.empty()) {
		const auto i = _dragSelected.find(view->data()->fullId());
		if (i != _dragSelected.end()) {
			result.selection = (_dragSelectAction == DragSelectAction::Selecting)
				? FullSelection
				: TextSelection();
			result.fullMessageSelected = (result.selection == FullSelection);
			return result;
		}
	}
	if (!_selected.empty() || !_dragSelected.empty()) {
		return computeRenderSelection(&_selected, view);
	} else if (view->data() == _selectedTextItem) {
		result.selection = _selectedTextSelection.flatSelection();
		result.messageSelection = &_selectedTextSelection;
	}
	return result;
}

Ui::ChatPaintContext ListWidget::preparePaintContext(
		const QRect &clip) const {
	return _delegate->listPreparePaintContext({
		.theme = _delegate->listChatTheme(),
		.clip = clip,
		.visibleAreaPositionGlobal = mapToGlobal(QPoint(0, _visibleTop)),
		.visibleAreaTop = _visibleTop,
		.visibleAreaWidth = width(),
		.visibleAreaHeight = _visibleBottom - _visibleTop,
	});
}

bool ListWidget::markingContentsRead() const {
	return _showFinished
		&& !_refreshingViewer
		&& _delegate->listMarkingContentRead();
}

bool ListWidget::countingReads() const {
	return _showFinished
		&& !_refreshingViewer
		&& controller()->widget()->countingReads();
}

bool ListWidget::markingMessagesRead() const {
	return markingContentsRead() && !session().supportMode();
}

void ListWidget::showFinished() {
	_showFinished = true;
	checkActivation();
}

void ListWidget::checkActivation() {
	if (_readMetricsTracker) {
		_readMetricsTracker->setScreenActive(countingReads());
	}
	if (_resizePending
		|| _visibleTop >= _visibleBottom
		|| !markingMessagesRead()) {
		return;
	}
	for (const auto &view : ranges::views::reverse(_items)) {
		const auto bottom = itemTop(view) + view->height();
		if (_visibleBottom + _itemsRevealHeight >= bottom) {
			const auto item = view->data();
			if (delegate()->listElementCanReadTill(view)) {
				delegate()->listMarkReadTill(item);
				return;
			}
		}
	}
}

void ListWidget::paintEvent(QPaintEvent *e) {
	const auto overlapped = _delegate->listIgnorePaintEvent(this, e);
	if (_readMetricsTracker) {
		_readMetricsTracker->setScreenActive(countingReads());
	}
	if (overlapped) {
		return;
	} else if (_translateTracker) {
		_translateTracker->startBunch();
	}
	const auto metricsStale = _readMetricsTracker
		&& base::take(_readMetricsStale);
	if (metricsStale) {
		_readMetricsTracker->startBatch(_visibleTop, _visibleBottom);
	}
	auto readTill = (HistoryItem*)nullptr;
	auto readContents = base::flat_set<not_null<HistoryItem*>>();
	auto startEffects = base::flat_set<not_null<const Element*>>();
	auto startInteractions = base::flat_set<not_null<const Element*>>();
	const auto markingAsViewed = markingMessagesRead();
	const auto markingContentRead = markingContentsRead();
	const auto interactionsWindow = controllerOrNull();
	const auto guard = gsl::finally([&] {
		if (_translateTracker) {
			_delegate->listAddTranslatedItems(_translateTracker.get());
			_translateTracker->finishBunch();
		}
		if (metricsStale) {
			_readMetricsTracker->endBatch();
		}
		if (!startEffects.empty()) {
			for (const auto &view : startEffects) {
				_emojiInteractions->playEffectOnRead(view);
			}
		}
		if (!startInteractions.empty()) {
			for (const auto &view : startInteractions) {
				_animatedStickersPlayed.emplace(view->data());
				interactionsWindow->emojiInteractions().startAutoplay(view);
			}
		}
		if (markingAsViewed && readTill) {
			_delegate->listMarkReadTill(readTill);
		}
		if (!readContents.empty() && markingContentRead) {
			_delegate->listMarkContentsRead(readContents);
		}
		_userpicsCache.clear();
	});

	auto p = QPainter(this);

	_pathGradient->startFrame(
		0,
		width(),
		std::min(st::msgMaxWidth / 2, width() / 2));

	auto clip = e->rect();

	auto collapseGapTotal = 0;
	for (const auto &gap : collapseGaps()) {
		collapseGapTotal += gap.height;
	}

	const auto from = std::lower_bound(
		begin(_items),
		end(_items),
		clip.top() - collapseGapTotal,
		[&](const auto &elem, int top) {
			return itemTop(elem) + elem->height() <= top;
		});
	const auto to = std::lower_bound(
		begin(_items),
		end(_items),
		clip.top() + clip.height(),
		[&](const auto &elem, int bottom) { return itemTop(elem) < bottom; });

	auto context = preparePaintContext(clip);
	context.highlightPathCache = &_highlightPathCache;
	const auto about = _aboutView
		? _aboutView
		: _delegate->listAboutView();
	const auto drawAboutView = [&] {
		if (!about || !about->view()) {
			return;
		}
		if (clip.y() >= about->top + about->height
			|| clip.y() + clip.height() <= about->top) {
			return;
		}
		const auto view = about->view();
		const auto top = about->top;
		auto aboutContext = context.translated(0, -top);
		const auto selection = itemRenderSelection(view);
		aboutContext.selection = selection.selection;
		aboutContext.fullMessageSelected = selection.fullMessageSelected;
		aboutContext.messageSelection = selection.messageSelection;
		p.translate(0, top);
		view->draw(p, aboutContext);
		p.translate(0, -top);
	};
	drawAboutView();
	if (from == end(_items)) {
		_delegate->listPaintEmpty(p, context);
		return;
	}
	if (_reactionsManager) {
		_reactionsManager->startEffectsCollection();
	}

	const auto session = &this->session();
	auto top = itemTop(from->get());

	auto nextGapIndex = 0;
	auto collapseShift = 0;
	for (; nextGapIndex < int(collapseGaps().size()); ++nextGapIndex) {
		const auto &gap = collapseGaps()[nextGapIndex];
		if (top < gap.absY) break;
		collapseShift += gap.height;
	}
	top += collapseShift;

	context = context.translated(0, -top);
	p.translate(0, top);
	const auto sendingAnimation = _delegate->listSendingAnimation();
	const auto keptToPaint = (_kept && !_kept->painted)
		? keptView()
		: nullptr;
	for (auto i = from; i != to; ++i) {
		while (nextGapIndex < int(collapseGaps().size())) {
			const auto &gap = collapseGaps()[nextGapIndex];
			if (top - collapseShift < gap.absY) break;
			top += gap.height;
			collapseShift += gap.height;
			context.translate(0, -gap.height);
			p.translate(0, gap.height);
			++nextGapIndex;
		}

		const auto view = *i;
		const auto item = view->data();
		const auto height = view->height();
		if (!sendingAnimation
			|| !sendingAnimation->hasAnimatedMessage(item)) {
			if (_reactionsManager) {
				context.reactionInfo
					= _reactionsManager->currentReactionPaintInfo();
			}
			context.outbg = view->hasOutLayout();
			const auto selection = itemRenderSelection(view);
			context.selection = selection.selection;
			context.fullMessageSelected = selection.fullMessageSelected;
			context.messageSelection = selection.messageSelection;
			context.highlight = _highlighter.state(item);
			view->draw(p, context);
			if (view == keptToPaint) {
				markKeptPainted();
			}
		}
		if (_translateTracker) {
			_translateTracker->add(view);
		}
		if (metricsStale && height > 0) {
			_readMetricsTracker->push(item, top, height);
		}
		const auto isSponsored = item->isSponsored();
		const auto isUnread = _delegate->listElementShownUnread(view)
			&& _delegate->listElementCanReadTill(view);
		const auto withReaction = context.reactionInfo
			&& item->hasUnreadReaction();
		const auto yShown = [&](int y) {
			return (_visibleBottom >= y && _visibleTop <= y);
		};
		const auto unreadShown = [&] {
			return item->history()->peer->isBroadcast()
				? yShown(top + height * 4 / 5)
				: (_visibleBottom > top && _visibleTop < top + height);
		};
		const auto markShown = (_context != Context::ChatPreview)
			&& (isSponsored
				? view->markSponsoredViewed(_visibleBottom - top)
				: withReaction
				? yShown(top + context.reactionInfo->position.y())
				: isUnread
				? unreadShown()
				: yShown(top + height / 2));
		if (markShown) {
			if (isSponsored) {
				session->sponsoredMessages().view(item->fullId());
			} else if (isUnread) {
				readTill = item;
			}
			if (markingContentRead
				&& item->hasUnwatchedEffect()
				&& _delegate->listAllowsReadEffect(view)) {
				startEffects.emplace(view);
			}
			if (markingContentRead
				&& interactionsWindow
				&& !item->out()
				&& !_animatedStickersPlayed.contains(item)
				&& !PowerSaving::On(PowerSaving::kEmojiChat)
				&& CanPlayEmojiInteraction(view)
				&& session->emojiStickersPack().hasAnimationsFor(item)) {
				startInteractions.emplace(view);
			}
			if (markingAsViewed && item->hasViews()) {
				session->api().views().scheduleIncrement(item);
			}
			if (withReaction) {
				readContents.insert(item);
			} else if (item->isUnreadMention()
				&& !item->isUnreadMedia()) {
				readContents.insert(item);
				if (markingContentRead) {
					_highlighter.enqueue({ item });
				}
			}
			if (item->hasUnreadPollVote()) {
				readContents.insert(item);
			}
		}
		session->data().reactions().poll(item, context.now);
		if (item->hasUnpaidContent()) {
			session->api().views().pollExtendedMedia(item);
		}
		if (_reactionsManager) {
			_reactionsManager->recordCurrentReactionEffect(
				item->fullId(),
				QPoint(0, top));
		}
		top += height;
		context.translate(0, -height);
		p.translate(0, height);
	}
	context.translate(0, top);
	p.translate(0, -top);

	paintUserpics(p, context, clip);
	paintDates(p, context, clip);
	paintForumThreadBars(p, context, clip);

	if (_replyButtonManager) {
		_replyButtonManager->paint(p, context);
	}
	if (_reactionsManager) {
		_reactionsManager->paint(p, context);
	}
}

void ListWidget::paintUserpics(
		QPainter &p,
		const Ui::ChatPaintContext &context,
		QRect clip) {
	if (_context == Context::ShortcutMessages) {
		return;
	}
	const auto session = &this->session();
	enumerateUserpics([&](not_null<Element*> view, QRect geometry) {
		// stop the enumeration if the userpic is below the painted rect
		if (geometry.y() >= clip.top() + clip.height()) {
			return false;
		}

		// paint the userpic if it intersects the painted rect
		if (rect::bottom(geometry) > clip.top()) {
			const auto item = view->data();
			const auto shift = context.gestureHorizontal.visualTranslationFor(
				item->id.bare);
			if (shift) {
				p.translate(shift, 0);
				update(geometry.united(geometry.translated(shift, 0)));
			}
			if (const auto from = view->displayFrom()) {
				Dialogs::Ui::PaintUserpic(
					p,
					from,
					validateVideoUserpic(from),
					_userpics[from],
					geometry.x(),
					geometry.y(),
					view->width(),
					geometry.width(),
					context.paused);
			} else if (const auto info = item->displayHiddenSenderInfo()) {
				if (info->customUserpic.empty()) {
					info->emptyUserpic.paintCircle(
						p,
						geometry.x(),
						geometry.y(),
						view->width(),
						geometry.width());
				} else {
					auto &userpic = _hiddenSenderUserpics[item->id];
					const auto valid = info->paintCustomUserpic(
						p,
						userpic,
						geometry.x(),
						geometry.y(),
						view->width(),
						geometry.width());
					if (!valid) {
						info->customUserpic.load(session, item->fullId());
					}
				}
			} else if (!view->bubbleless()) {
				Unexpected("Corrupt forwarded information in message.");
			}
			if (shift) {
				p.translate(-shift, 0);
			}
		}
		return true;
	});
}

ListWidget::VideoUserpic *ListWidget::validateVideoUserpic(
		not_null<PeerData*> peer) {
	if (!peer->isPremium()
		|| peer->userpicPhotoUnknown()
		|| !peer->userpicHasVideo()) {
		_videoUserpics.remove(peer);
		return nullptr;
	}
	const auto i = _videoUserpics.find(peer);
	if (i != end(_videoUserpics)) {
		return i->second.get();
	}
	const auto repaint = [=] {
		if (_resizePending) {
			return;
		}
		enumerateUserpics([&](not_null<Element*> view, QRect geometry) {
			if (geometry.y() >= _visibleBottom) {
				return false;
			}
			if (rect::bottom(geometry) > _visibleTop) {
				if (const auto from = view->data()->displayFrom()) {
					if (from == peer) {
						rtlupdate(geometry);
					}
				}
			}
			return true;
		});
	};
	return _videoUserpics.emplace(peer, std::make_unique<VideoUserpic>(
		peer,
		repaint
	)).first->second.get();
}

void ListWidget::paintDates(
		QPainter &p,
		const Ui::ChatPaintContext &context,
		QRect clip) {
	if (HidesDates(_context)) {
		return;
	}

	auto dateHeight = st::msgServicePadding.bottom() + st::msgServiceFont->height + st::msgServicePadding.top();
	auto scrollDateOpacity = _scrollDateOpacity.value(_scrollDateShown ? 1. : 0.);
	enumerateDates([&](not_null<Element*> view, int itemtop, int dateTop) {
		// stop the enumeration if the date is above the painted rect
		if (dateTop + dateHeight <= clip.top()) {
			return false;
		}

		const auto displayDate = view->displayDate();
		auto dateInPlace = displayDate;
		if (dateInPlace) {
			const auto correctDateTop = itemtop + st::msgServiceMargin.top();
			dateInPlace = (dateTop < correctDateTop + dateHeight);
		}
		//bool noFloatingDate = (item->date.date() == lastDate && displayDate);
		//if (noFloatingDate) {
		//	if (itemtop < showFloatingBefore) {
		//		noFloatingDate = false;
		//	}
		//}

		// paint the date if it intersects the painted rect
		if (dateTop < clip.top() + clip.height()) {
			auto opacity = (dateInPlace/* || noFloatingDate*/) ? 1. : scrollDateOpacity;
			if (opacity > 0.) {
				p.setOpacity(opacity);
				int dateY = /*noFloatingDate ? itemtop :*/ (dateTop - st::msgServiceMargin.top());
				int width = view->width();
				if (const auto date = view->Get<HistoryView::DateBadge>()) {
					date->paint(p, context.st, dateY, width, _isChatWide);
				} else {
					ServiceMessagePainter::PaintDate(
						p,
						context.st,
						ItemDateText(
							view->data(),
							IsItemScheduledUntilOnline(view->data())),
						dateY,
						width,
						_isChatWide);
				}
			}
		}
		return true;
	});
}

void ListWidget::paintForumThreadBars(
		QPainter &p,
		const Ui::ChatPaintContext &context,
		QRect clip) {
	p.setOpacity(1.);
	const auto barHeight = st::msgServicePadding.bottom()
		+ st::msgServiceFont->height
		+ st::msgServicePadding.top();
	enumerateForumThreadBars([&](not_null<Element*> view, int itemtop, int barTop) {
		// stop the enumeration if the bar is above the painted rect
		if (barTop + barHeight <= clip.top()) {
			return false;
		}

		const auto displayBar = view->displayForumThreadBar();
		auto barInPlace = displayBar;
		if (barInPlace) {
			const auto correctBarTop = itemtop + view->displayedDateHeight() + st::msgServiceMargin.top();
			barInPlace = (barTop < correctBarTop + st::msgServiceMargin.top());
		}

		// paint the bar if it intersects the painted rect
		if (barTop < clip.top() + clip.height()) {
			const auto barY = barTop - st::msgServiceMargin.top();
			const auto width = view->width();
			if (const auto bar = view->Get<ForumThreadBar>()) {
				bar->paint(
					p,
					context.st,
					barY,
					width,
					_isChatWide,
					!barInPlace);
			} else {
				_forumThreadBarWidth = ForumThreadBar::PaintForGetWidth(
					p,
					context.st,
					view,
					_forumThreadBarUserpicView,
					barY,
					width,
					_isChatWide);
			}
		}
		return true;
	});
}

void ListWidget::maybeMarkReactionsRead(not_null<HistoryItem*> item) {
	const auto view = viewForItem(item);
	if (!view || !markingContentsRead()) {
		return;
	}
	const auto top = itemTop(view);
	const auto reactionCenter
		= view->reactionButtonParameters({}, {}).center.y();
	if (top + reactionCenter < _visibleTop
		|| top + view->height() > _visibleBottom) {
		return;
	}
	_delegate->listMarkContentsRead({ item });
}

bool ListWidget::eventHook(QEvent *e) {
	if (e->type() == QEvent::TouchBegin
		|| e->type() == QEvent::TouchUpdate
		|| e->type() == QEvent::TouchEnd
		|| e->type() == QEvent::TouchCancel) {
		QTouchEvent *ev = static_cast<QTouchEvent*>(e);
		if (ev->device()->type() == QInputDevice::DeviceType::TouchScreen) {
			touchEvent(ev);
			return true;
		}
	}
	return RpWidget::eventHook(e);
}

void ListWidget::applyDragSelection() {
	if (!hasSelectRestriction()) {
		applyDragSelection(_selected);
	}
	clearDragSelection();
	pushSelectedItems();
}

void ListWidget::applyDragSelection(SelectedMap &applyTo) const {
	if (_dragSelectAction == DragSelectAction::Selecting) {
		auto already = int(applyTo.size());
		for (const auto &itemId : _dragSelected) {
			if (applyTo.size() >= MaxSelectedItems) {
				break;
			} else if (!applyTo.contains(itemId)) {
				if (const auto item = session().data().message(itemId)) {
					if (isGoodForSelection(applyTo, item, already)) {
						addToSelection(applyTo, item);
					}
				}
			}
		}
	} else if (_dragSelectAction == DragSelectAction::Deselecting) {
		for (const auto &itemId : _dragSelected) {
			removeFromSelection(applyTo, itemId);
		}
	}
}

TextForMimeData ListWidget::getSelectedText() const {
	return getSelectedTextParts().composed();
}

HistorySelectedTextParts ListWidget::getSelectedTextParts() const {
	if (_selectedTextItem
		&& SecretChats::ExpiredItem(
		_selectedTextItem)) {
		return {};
	}
	auto selected = _selected;

	if (_mouseAction == MouseAction::Selecting && !_dragSelected.empty()) {
		applyDragSelection(selected);
	}

	if (selected.empty()) {
		if (const auto view = viewForItem(_selectedTextItem)) {
			return { .texts = { view->selectedText(_selectedTextSelection) } };
		} else if (_selectedTextItem) {
			return { .texts = { _selectedText } };
		}
		return { .texts = { _widgetSelection->text() } };
	}

	const auto richContext = (selected.size() > 1);
	auto groups = base::flat_set<not_null<const Data::Group*>>();
	auto entries = std::vector<HistorySelectedTextEntry>();
	entries.reserve(selected.size());

	const auto addItem = [&](not_null<HistoryItem*> item) {
		entries.push_back({ item, nullptr });
	};
	const auto addGroup = [&](not_null<const Data::Group*> group) {
		Expects(!group->items.empty());

		entries.push_back({ group->items.back(), group.get() });
	};

	for (const auto &[itemId, data] : selected) {
		if (const auto item = session().data().message(itemId)) {
			if (const auto group = session().data().groups().find(item)) {
				if (groups.contains(group)) {
					continue;
				}
				if (isSelectedGroup(selected, group)) {
					groups.emplace(group);
					addGroup(group);
				} else {
					addItem(item);
				}
			} else {
				addItem(item);
			}
		}
	}
	ranges::sort(
		entries,
		[&](
			const HistorySelectedTextEntry &a,
			const HistorySelectedTextEntry &b) {
			return _delegate->listIsLessInOrder(a.item, b.item);
		});
	return HistorySelectedItemsTextParts(entries, richContext);
}

Iv::RichPageBlocksSlice ListWidget::getSelectedRichBlocks(
		bool leafAlone) const {
	auto selected = _selected;

	if (_mouseAction == MouseAction::Selecting && !_dragSelected.empty()) {
		applyDragSelection(selected);
	}

	if (selected.empty()) {
		const auto view = viewForItem(_selectedTextItem);
		return view
			? view->selectedRichBlocks(_selectedTextSelection, leafAlone)
			: Iv::RichPageBlocksSlice();
	} else if (selected.size() != 1) {
		return {};
	}
	const auto item = session().data().message(selected.front().first);
	return (!item || session().data().groups().find(item))
		? Iv::RichPageBlocksSlice()
		: HistoryItemRichBlocks(item);
}

void ListWidget::copySelectedText(
		bool withImageText,
		Iv::RichCopyFormat format) {
	if (showCopyRestrictionForSelected()) {
		return;
	}
	auto text = getSelectedTextParts();
	if (text.empty() && (!withImageText || text.images.empty())) {
		return;
	}
	CopySelection({
		.show = _delegate->listUiShow(),
		.session = &session(),
		.text = std::move(text),
		.blocks = getSelectedRichBlocks(
			format != Iv::RichCopyFormat::Text),
		.withImageText = withImageText,
		.format = format,
	});
}

MessageIdsList ListWidget::getSelectedIds() const {
	return collectSelectedIds();
}

bool ListWidget::canDeleteSelected() const {
	const auto items = collectSelectedItems();
	return !items.empty()
		&& ranges::all_of(items, &SelectedItem::canDelete);
}

SelectedItems ListWidget::getSelectedItems() const {
	return collectSelectedItems();
}

TextSelection ListWidget::getSelectedTextRange(
		not_null<HistoryItem*> item) const {
	if (!hasSelectedText()) {
		return TextSelection();
	} else if (_selectedTextItem == item) {
		return _selectedTextSelection.flatRangeForEdit();
	} else if (const auto view = viewForItem(_selectedTextItem)) {
		if (view->textItem() == item) {
			return _selectedTextSelection.flatRangeForEdit();
		}
	}
	return TextSelection();
}

MessageSelection ListWidget::getSelectedTextSelection(
		not_null<HistoryItem*> item) const {
	return (_selectedTextItem == item)
		? _selectedTextSelection
		: MessageSelection();
}

int ListWidget::findItemIndexByY(int y) const {
	Expects(!_items.empty());

	auto gapShift = 0;
	for (const auto &gap : collapseGaps()) {
		if (y < gap.absY + gapShift) {
			break;
		}
		gapShift += gap.height;
	}
	y -= gapShift;

	if (y < _itemsTop) {
		return 0;
	}
	auto i = std::lower_bound(
		begin(_items),
		end(_items),
		y,
		[this](auto &elem, int top) {
		return this->itemTop(elem) + elem->height() <= top;
	});
	return std::min(int(i - begin(_items)), int(_items.size() - 1));
}

not_null<Element*> ListWidget::findItemByY(int y) const {
	return _items[findItemIndexByY(y)];
}

Element *ListWidget::strictFindItemByY(int y) const {
	if (_items.empty()) {
		return nullptr;
	}
	auto gapTotal = 0;
	for (const auto &gap : collapseGaps()) {
		gapTotal += gap.height;
	}
	return (y >= _itemsTop && y < _itemsTop + _itemsHeight + gapTotal)
		? findItemByY(y).get()
		: nullptr;
}

auto ListWidget::countScrollState() const -> ScrollTopState {
	if (_items.empty()
		|| (_itemsKnownTillEnd && atNewestEdge())
		|| keepsBottomForSending()) {
		return { Data::MessagePosition(), 0 };
	}
	const auto index = findItemIndexByY(_visibleTop);
	for (auto i = index, count = int(_items.size()); i != count; ++i) {
		const auto view = _items[i];
		if (!view->data()->isSponsored()) {
			return {
				view->data()->position(),
				_visibleTop - itemTop(view),
			};
		}
	}
	return { Data::MessagePosition(), 0 };
}

void ListWidget::keyPressEvent(QKeyEvent *e) {
	const auto key = e->key();
	const auto modifiers = e->modifiers()
		& ~(Qt::KeypadModifier | Qt::GroupSwitchModifier);
	const auto hasModifiers = (modifiers != Qt::NoModifier);
	if (_middleClickAutoscroll.active() && key == Qt::Key_Escape) {
		_middleClickAutoscroll.stop();
		return;
	}

	const auto count = accessibilityChildCount();
	if (count > 0 && Ui::ScreenReaderModeActive()) {
		if (_accessibilityFocusedItem) {
			const auto elements = accessibleElements();
			const auto barIndex
				= accessibilityUnreadBarIndex();
			if (AccessibilityItemAtIndex(
					_accessibilityFocusedIndex,
					elements,
					barIndex) != _accessibilityFocusedItem) {
				// The focused item is still the same message, but
				// its index in accessibleElements() shifted (the list
				// was mutated since the last navigation, possibly by
				// an unread bar appearing right at the cached index).
				// Repair the cached index in-place without emitting a
				// focus change — the framework still thinks the
				// focused child is _accessibilityFocusedItem and we
				// are only catching up our bookkeeping. If the item
				// is not in the loaded slice anymore the index is
				// invalidated instead: selection and media actions
				// dispatch by index, and a stale one would silently
				// operate on whatever unrelated row occupies it now.
				_accessibilityFocusedIndex = -1;
				for (auto i = 0, n = int(elements.size());
					i < n; ++i) {
					if (elements[i]->data().get()
						== _accessibilityFocusedItem) {
						_accessibilityFocusedIndex =
							(barIndex >= 0 && i >= barIndex)
							? (i + 1)
							: i;
						break;
					}
				}
			}
		} else if (_accessibilityFocusedIndex >= 0) {
			// A nonnegative index with no cached item means the unread
			// bar was focused. Follow the bar to wherever it sits now
			// (rows inserted or removed above shift its index), or
			// invalidate the focus when the bar is gone: the row that
			// occupies the old index was never announced to the user.
			_accessibilityFocusedIndex = accessibilityUnreadBarIndex();
		}
		const auto plainKey = (modifiers == Qt::NoModifier);
		const auto shiftRange = (modifiers == Qt::ShiftModifier)
			&& (key == Qt::Key_Up || key == Qt::Key_Down);
		auto newIndex = _accessibilityFocusedIndex;
		switch (key) {
		case Qt::Key_Down:
			if (plainKey || shiftRange) {
				newIndex = std::min(
					(newIndex < 0)
						? accessibilityNewestIndex(count)
						: (newIndex + 1),
					count - 1);
			}
			break;
		case Qt::Key_Up:
			if (plainKey || shiftRange) {
				newIndex = std::max(
					(newIndex < 0)
						? accessibilityNewestIndex(count)
						: (newIndex - 1),
					0);
			}
			break;
		case Qt::Key_PageDown: {
			if (plainKey) {
				const auto pageHeight = _visibleBottom - _visibleTop;
				auto remaining = pageHeight;
				while (newIndex + 1 < count && remaining > 0) {
					++newIndex;
					const auto rect = accessibilityChildRect(newIndex);
					remaining -= rect.height();
				}
			}
			break;
		}
		case Qt::Key_PageUp: {
			if (plainKey) {
				const auto pageHeight = _visibleBottom - _visibleTop;
				auto remaining = pageHeight;
				while (newIndex - 1 >= 0 && remaining > 0) {
					--newIndex;
					const auto rect = accessibilityChildRect(newIndex);
					remaining -= rect.height();
				}
			}
			break;
		}
		case Qt::Key_Home:
			if (plainKey) {
				newIndex = 0;
			}
			break;
		case Qt::Key_End:
			if (plainKey) {
				newIndex = count - 1;
			}
			break;
		default:
			break;
		}
		if (newIndex != _accessibilityFocusedIndex
			&& newIndex >= 0
			&& newIndex < count) {
			const auto elements = accessibleElements();
			const auto barIndex
				= accessibilityUnreadBarIndex();
			const auto item = AccessibilityItemAtIndex(
				newIndex,
				elements,
				barIndex);
			_explicitNavigations.fire(item ? item->fullId() : FullMsgId());
			if (shiftRange) {
				extendAccessibilitySelection(
					_accessibilityFocusedIndex,
					newIndex);
			} else {
				_accessibilitySelectionAnchor = nullptr;
			}
			setAccessibilityFocusedItem(newIndex, item);

			const auto rect = accessibilityChildRect(newIndex);
			if (!rect.isEmpty()) {
				if (rect.top() < _visibleTop) {
					_delegate->listScrollTo(rect.top());
				} else if (rect.bottom() > _visibleBottom) {
					_delegate->listScrollTo(
						rect.bottom()
							- (_visibleBottom - _visibleTop));
				}
			}

			if (markingMessagesRead() && item) {
				_delegate->listMarkReadTill(item);
			}

			e->accept();
			return;
		}

		if (shiftRange) {
			e->accept();
			return;
		}

		if (key == Qt::Key_Space) {
			// Ctrl+Space toggles selection of the focused message and
			// thereby enters "selection mode". While any message stays
			// selected, plain Space keeps toggling (mirroring how mouse
			// clicks work for sighted users once selection is active);
			// with nothing selected it plays/pauses the focused media.
			if (modifiers == Qt::ControlModifier) {
				_accessibilitySelectionAnchor = nullptr;
				toggleMessageSelection();
				e->accept();
				return;
			} else if (modifiers == Qt::NoModifier) {
				if (hasSelectedItems()) {
					_accessibilitySelectionAnchor = nullptr;
					toggleMessageSelection();
				} else {
					playPauseFocusedMedia();
				}
				e->accept();
				return;
			}
		}
	}

	if (key == Qt::Key_Escape || key == Qt::Key_Back) {
		if (hasSelectedText()
			|| hasSelectedItems()
			|| _widgetSelection->has()) {
			cancelSelection();
		} else {
			_delegate->listCancelRequest();
		}
	} else if (e == QKeySequence::Copy
		&& canCopySelected()
		&& !showCopyRestriction()
		&& (_widgetSelection->has() || !hasCopyRestrictionForSelected())) {
		copySelectedText();
	} else if (IsCopyWithImageTextShortcut(e, &session())
		&& canCopySelected()
		&& !showCopyRestriction()
		&& (_widgetSelection->has() || !hasCopyRestrictionForSelected())) {
		copySelectedText(true);
#ifdef Q_OS_MACOS
	} else if (key == Qt::Key_E
		&& e->modifiers().testFlag(Qt::ControlModifier)
		&& !showCopyRestriction()
		&& !hasCopyRestrictionForSelected()) {
		TextUtilities::SetClipboardText(getSelectedText(), QClipboard::FindBuffer);
#endif // Q_OS_MACOS
	} else if (e == QKeySequence::Delete || key == Qt::Key_Backspace) {
		_delegate->listDeleteRequest();
	} else if (KeyboardTextSelection::IsExtendKey(key)
		&& (e->modifiers() & Qt::ShiftModifier)
		&& hasSelectedText()) {
		const auto view = viewForItem(_selectedTextItem);
		const auto next = view
			? _keyboardTextSelection.extend(
				view,
				_selectedTextSelection,
				key,
				e->modifiers())
			: std::optional<MessageSelection>();
		if (next) {
			setTextSelection(view, *next);
			e->accept();
		} else {
			e->ignore();
		}
	} else if (!hasModifiers
		&& ((key == Qt::Key_Up)
			|| (key == Qt::Key_Down)
			|| (key == Qt::Key_PageUp)
			|| (key == Qt::Key_PageDown))) {
		_scrollKeyEvents.fire(std::move(e));
	} else if (((key == Qt::Key_O)
		&& (modifiers == Qt::ControlModifier))
		|| (!(modifiers & ~Qt::ShiftModifier)
			&& key != Qt::Key_Shift)) {
		_delegate->listTryProcessKeyInput(e);
	} else {
		e->ignore();
	}
}

auto ListWidget::scrollKeyEvents() const
-> rpl::producer<not_null<QKeyEvent*>> {
	return _scrollKeyEvents.events();
}

void ListWidget::mouseDoubleClickEvent(QMouseEvent *e) {
	registerReadMetricsActivity();
	mouseActionStart(e->globalPosition().toPoint(), e->button());
	trySwitchToWordSelection();
	if (!ClickHandler::getActive()
		&& !ClickHandler::getPressed()
		&& (_mouseCursorState == CursorState::None
			|| _mouseCursorState == CursorState::Date)
		&& _selected.empty()
		&& _overElement
		&& (_overElement->data()->isRegular()
			|| CanReplyToEphemeral(_overElement->data()))) {
		mouseActionCancel();
		switch (CurrentQuickAction()) {
		case DoubleClickQuickAction::Reply: {
			replyToMessageRequestNotify({ _overElement->data()->fullId() });
		} break;
		case DoubleClickQuickAction::React: {
			toggleFavoriteReaction(_overElement);
		} break;
		default: break;
		}
	}
}

void ListWidget::toggleFavoriteReaction(not_null<Element*> view) const {
	const auto item = view->data();
	const auto favorite = session().data().reactions().favoriteId();
	if (_delegate->listShowReactPremiumError(item, favorite)
		|| !ranges::contains(
			Data::LookupPossibleReactions(item).recent,
			favorite,
			&Data::Reaction::id)) {
		return;
	} else if (!ranges::contains(item->chosenReactions(), favorite)) {
		if (const auto top = itemTop(view); top >= 0) {
			view->animateReaction({ .id = favorite });
		}
	}
	item->toggleReaction(favorite, HistoryReactionSource::Quick);
}

void ListWidget::trySwitchToWordSelection() {
	auto selectingSome = (_mouseAction == MouseAction::Selecting)
		&& hasSelectedText();
	auto willSelectSome = (_mouseAction == MouseAction::None)
		&& !hasSelectedItems();
	auto checkSwitchToWordSelection = _overElement
		&& (_mouseSelectType == TextSelectType::Letters)
		&& (selectingSome || willSelectSome);
	if (checkSwitchToWordSelection) {
		switchToWordSelection();
	}
}

void ListWidget::switchToWordSelection() {
	Expects(_overElement != nullptr);

	StateRequest request;
	request.flags |= Ui::Text::StateRequest::Flag::LookupSymbol;
	auto dragState = _overElement->textState(_pressState.point, request);
	if (dragState.cursor != CursorState::Text) {
		return;
	}
	_mouseTextAnchor = dragState;
	_mouseSelectType = TextSelectType::Words;
	if (_mouseAction == MouseAction::None) {
		_mouseAction = MouseAction::Selecting;
		setTextSelection(
			_overElement,
			_overElement->selectionFromStates(
				_mouseTextAnchor,
				dragState,
				_mouseSelectType));
	}
	mouseActionUpdate();

	_trippleClickPoint = _mousePosition;
	_trippleClickStartTime = crl::now();
}

void ListWidget::validateTrippleClickStartTime() {
	if (_trippleClickStartTime) {
		const auto elapsed = (crl::now() - _trippleClickStartTime);
		if (elapsed >= QApplication::doubleClickInterval()) {
			_trippleClickStartTime = 0;
		}
	}
}

void ListWidget::contextMenuEvent(QContextMenuEvent *e) {
	if (e->reason() == QContextMenuEvent::Mouse) {
		mouseActionUpdate(e->globalPos());
	}
	if (_widgetTouch->mouseMenu(e)) {
		e->accept();
		return;
	}
	if (e->reason() == QContextMenuEvent::Mouse
		&& _aboutView
		&& _aboutView->changeHelloSticker(ClickHandler::getActive())) {
		mouseActionUpdate(e->globalPos());
		update();
		e->accept();
		return;
	}
	showContextMenu(e);
	_widgetSelection->watch(_menu.get());
}

void ListWidget::setupHighlightedMenuShortcut() {
	_highlighter.highlightingValue() | rpl::on_next([=](bool active) {
		Shortcuts::SetHighlightedMenuShortcut(this, active);
	}, lifetime());
	Shortcuts::Requests(
	) | rpl::on_next([=](not_null<Shortcuts::Request*> request) {
		if (!isVisible()
			|| !window()->isActiveWindow()
			|| !controllerOrNull()
			|| controller()->isLayerShown()) {
			return;
		}
		const auto highlighted = _highlighter.highlightedId();
		const auto id = highlighted
			? highlighted
			: controller()->activeChatEntryCurrent().fullId;
		if (id
			&& (highlighted || viewForItem(id))
			&& request->check(
				Shortcuts::Command::ShowHighlightedMessageMenu,
				highlighted ? 2 : 1)) {
			request->handle([=] {
				if (const auto view = viewForItem(id)) {
					showHighlightedMenu(view);
					return true;
				}
				return false;
			});
		}
	}, lifetime());
}

void ListWidget::showHighlightedMenu(not_null<Element*> view) {
	if (view->isHiddenByGroup()) {
		const auto group = session().data().groups().find(view->data());
		const auto leader = group
			? viewForItem(group->items.front())
			: nullptr;
		if (!leader) {
			return;
		}
		view = leader;
	}
	const auto local = view->countGeometry().translated(0, itemTop(view));
	if (!visibleRegion().intersects(local)) {
		return;
	}
	const auto point = QPoint(rect::center(local).x(), rect::bottom(local));
	auto event = QContextMenuEvent(
		QContextMenuEvent::Keyboard,
		point,
		mapToGlobal(point));
	showContextMenu(&event, false, HighlightedMenuTarget{ view, local });
	_widgetSelection->watch(_menu.get());
}

void ListWidget::showContextMenu(
		QContextMenuEvent *e,
		bool showFromTouch,
		std::optional<HighlightedMenuTarget> highlighted) {
	if (!controllerOrNull()) {
		// Every entry of this menu needs a window, like in the chat preview.
		return;
	}
	if (e->reason() == QContextMenuEvent::Mouse) {
		mouseActionUpdate(e->globalPos());
	} else if (e->reason() == QContextMenuEvent::Keyboard
		&& !highlighted
		&& _accessibilityFocusedItem) {
		_overItemExact = _accessibilityFocusedItem;
		if (const auto view = viewForItem(_accessibilityFocusedItem)) {
			_overElement = view;
		}
	}

	const auto link = highlighted ? nullptr : ClickHandler::getActive();
	if (controller()->showFrozenError()) {
		return;
	} else if (link
		&& !link->property(
			kSendReactionEmojiProperty).value<Data::ReactionId>().empty()
		&& _reactionsManager
		&& _reactionsManager->showContextMenu(
			this,
			e,
			session().data().reactions().favoriteId())) {
		return;
	}
	const auto overItem = highlighted
		? highlighted->view->data().get()
		: _overItemExact
		? _overItemExact
		: _overElement
		? _overElement->data().get()
		: nullptr;
	if (link
		&& link->property(kFastShareProperty).value<bool>()
		&& overItem) {
		if (const auto view = viewForItem(overItem)) {
			const auto rightSize = view->rightActionSize().value_or(QSize());
			const auto parameters = view->reactionButtonParameters({}, {});
			const auto reactionsSkip = view->embedReactionsInBubble()
				? 0
				: parameters.reactionsHeight;
			const auto top = itemTop(view)
				+ view->height()
				- reactionsSkip
				- parameters.keyboardHeight
				- _visibleTop
				- rightSize.height();
			const auto right = rect::right(view->innerGeometry())
				- st::historyFastShareLeft
				- rightSize.width();
			ShowTopPeersSelector(
				this,
				controller()->uiShow(),
				overItem->fullId(),
				parentWidget()->mapToGlobal(QPoint(right, top)));
			return;
		}
	}
	const auto clickedReaction = Reactions::ReactionIdOfLink(link);
	const auto linkPhoneNumber = link
		? link->property(kPhoneNumberLinkProperty).toString()
		: QString();
	const auto linkUserpicPeerId = (link && _overSenderUserpicItemId)
		? PeerId(link->property(kPeerLinkPeerIdProperty).toULongLong())
		: PeerId();
	_whoReactedMenuLifetime.destroy();
	const auto leaderOrSelf = [&]() -> HistoryItem* {
		if (!overItem) {
			return nullptr;
		}
		const auto group = session().data().groups().find(overItem);
		return group ? group->items.front().get() : overItem;
	}();
	if (!clickedReaction.empty() && leaderOrSelf) {
		if (clickedReaction.paid()) {
			Payments::ShowPaidReactionDetails(
				controller(),
				leaderOrSelf,
				viewForItem(leaderOrSelf),
				HistoryReactionSource::Selector);
			e->accept();
			return;
		} else if (Api::WhoReactedExists(
				leaderOrSelf,
				Api::WhoReactedList::One)) {
			HistoryView::ShowWhoReactedMenu(
				&_menu,
				e->globalPos(),
				this,
				leaderOrSelf,
				clickedReaction,
				controller(),
				_whoReactedMenuLifetime);
			e->accept();
			return;
		} else if (HistoryView::ShowReactionPreview(
				controller(),
				leaderOrSelf->fullId(),
				clickedReaction)) {
			return;
		}
	}
	if (!linkPhoneNumber.isEmpty()) {
		PhoneClickHandler(&session(), linkPhoneNumber).onClick(
			prepareClickContext(
				Qt::LeftButton,
				_overItemExact ? _overItemExact->fullId() : FullMsgId()));
		return;
	} else if (linkUserpicPeerId) {
		_menu = _delegate->listFillSenderUserpicMenu(linkUserpicPeerId);
		if (_menu) {
			Window::AddSenderUserpicModerateAction(
				controller(),
				session().data().message(_overSenderUserpicItemId),
				Ui::Menu::CreateAddActionCallback(_menu.get()));
			_menu->setForcedOrigin(Ui::PanelAnimation::Origin::BottomLeft);
			_menu->popup(e->globalPos());
			e->accept();
			return;
		}
	}

	auto request = ContextMenuRequest(controller());

	if (highlighted) {
		request.view = highlighted->view;
		request.item = overItem;
		request.pointState = PointState::Inside;
	} else {
		request.link = link;
		request.view = _overElement;
		request.item = overItem;
		request.pointState = _overState.pointState;
		request.quote = (_overElement
			&& _selectedTextItem == _overElement->data())
			? _overElement->selectedReplyQuote(_selectedTextSelection)
			: SelectedQuote();
		request.selectedText = _selectedText;
		request.selectedItems = collectSelectedItems();
		request.richSelection = request.selectedItems.empty()
			&& _selectedTextSelection.isRichPage();
		const auto hasSelection = !request.selectedItems.empty()
			|| !request.selectedText.empty();
		request.overSelection = (showFromTouch && hasSelection)
			|| (_overElement
				&& isInsideSelection(_overElement, overItem, _overState));
	}

	_menu = FillContextMenu(this, request);
	if (_menu->empty()) {
		_menu = nullptr;
		return;
	}

	using namespace HistoryView::Reactions;
	const auto desiredPosition = e->globalPos();
	const auto reactItem = highlighted ? overItem : (_overElement
		&& _overState.pointState != PointState::Outside)
		? _overElement->data().get()
		: nullptr;
	auto reactionTop = std::optional<int>();
	const auto attached = reactItem
		? AttachSelectorToMenu(
			_menu.get(),
			controller(),
			desiredPosition,
			reactItem,
			[=](ChosenReaction reaction) { reactionChosen(reaction); },
			ItemReactionsAbout(reactItem),
			&reactionTop)
		: AttachSelectorResult::Skipped;
	if (attached == AttachSelectorResult::Failed) {
		_menu = nullptr;
		return;
	}
	HistoryView::AttachPollOptionTabs(_menu.get(), desiredPosition);
	if (highlighted) {
		HistoryView::PopupAtHighlightedMessage(
			_menu.get(),
			this,
			highlighted->bounds,
			highlighted->view->hasRightLayout(),
			reactionTop);
	} else if (attached == AttachSelectorResult::Attached) {
		_menu->popupPrepared();
	} else {
		_menu->popup(desiredPosition);
	}
	e->accept();
}

void ListWidget::reactionChosen(ChosenReaction reaction) {
	const auto item = session().data().message(reaction.context);
	if (!item) {
		return;
	} else if (reaction.id.paid()) {
		Payments::ShowPaidReactionDetails(
			controller(),
			item,
			viewForItem(item),
			HistoryReactionSource::Selector);
		return;
	} else if (_delegate->listShowReactPremiumError(item, reaction.id)) {
		if (_menu) {
			_menu->hideMenu();
		}
		return;
	}
	item->toggleReaction(reaction.id, HistoryReactionSource::Selector);
	if (!ranges::contains(item->chosenReactions(), reaction.id)) {
		return;
	} else if (const auto view = viewForItem(item)) {
		const auto geometry = reaction.localGeometry.isEmpty()
			? mapFromGlobal(reaction.globalGeometry)
			: reaction.localGeometry;
		if (const auto top = itemTop(view); top >= 0) {
			view->animateReaction({
				.id = reaction.id,
				.flyIcon = reaction.icon,
				.flyFrom = geometry.translated(0, -top),
			});
		}
	}
}

void ListWidget::mousePressEvent(QMouseEvent *e) {
	_widgetSelection->listPress(e->button(), bool(_menu));
	if (_menu) {
		e->accept();
		return; // ignore mouse press, that was hiding context menu
	}
	if (_overlayHost) {
		_overlayHost->handleClickOutside(e->pos());
	}
	if (_middleClickAutoscroll.active()) {
		_middleClickAutoscroll.stop();
		e->accept();
		return;
	}
	if (e->button() == Qt::MiddleButton) {
		mouseActionCancel();
		ClickHandler::unpressed();
		_middleClickAutoscroll.toggleOrBeginHold(
			e->globalPosition().toPoint());
		e->accept();
		return;
	}
	_mouseActive = true;
	registerReadMetricsActivity();
	mouseActionStart(e->globalPosition().toPoint(), e->button());
}

void ListWidget::onTouchScrollTimer() {
	auto nowTime = crl::now();
	if (_touchScrollState == Ui::TouchScrollState::Acceleration && _touchWaitingAcceleration && (nowTime - _touchAccelerationTime) > 40) {
		_touchScrollState = Ui::TouchScrollState::Manual;
		touchResetSpeed();
	} else if (_touchScrollState == Ui::TouchScrollState::Auto || _touchScrollState == Ui::TouchScrollState::Acceleration) {
		const auto elapsed = int(nowTime - _touchTime);
		const auto delta = _touchSpeed * elapsed / 1000;
		const auto consumedHorizontal = consumeScrollAction(
			delta,
			Qt::NoScrollPhase,
			_touchPos);
		if (consumedHorizontal) {
			_horizontalScrollLocked = true;
		} else if (!_horizontalScrollLocked && delta.y()) {
			Tgw::ListScroll::Input(this);
		}
		const auto weak = base::make_weak(this);
		const auto hasScrolled = consumedHorizontal
			|| (!_horizontalScrollLocked
				&& _touchElastic.fling(delta));
		if (!weak) {
			return;
		}
		if (_touchSpeed.isNull() || !hasScrolled) {
			_touchScrollState = Ui::TouchScrollState::Manual;
			_touchScroll = false;
			_horizontalScrollLocked = false;
			_touchScrollTimer.cancel();
			_touchElastic.finish();
			if (!weak) {
				return;
			}
		} else {
			_touchTime = nowTime;
		}
		touchDeaccelerate(elapsed);
	}
}

void UpdateTouchSpeed(
		QPoint &speed,
		crl::time &speedTime,
		QPoint &prevPos,
		bool &prevPosValid,
		QPoint pos,
		Ui::TouchScrollState state) {
	const auto nowTime = crl::now();
	if (prevPosValid) {
		const int elapsed = nowTime - speedTime;
		if (elapsed) {
			const QPoint newPixelDiff = (pos - prevPos);
			const QPoint pixelsPerSecond = newPixelDiff * (1000 / elapsed);

			// fingers are inacurates, we ignore small changes to avoid stopping the autoscroll because
			// of a small horizontal offset when scrolling vertically
			const int newSpeedY = (std::abs(pixelsPerSecond.y())
				> Ui::kFingerAccuracyThreshold)
				? pixelsPerSecond.y()
				: 0;
			const int newSpeedX = (std::abs(pixelsPerSecond.x())
				> Ui::kFingerAccuracyThreshold)
				? pixelsPerSecond.x()
				: 0;
			if (state == Ui::TouchScrollState::Auto) {
				const int oldSpeedY = speed.y();
				const int oldSpeedX = speed.x();
				if ((oldSpeedY <= 0 && newSpeedY <= 0) || ((oldSpeedY >= 0 && newSpeedY >= 0)
					&& (oldSpeedX <= 0 && newSpeedX <= 0)) || (oldSpeedX >= 0 && newSpeedX >= 0)) {
					speed.setY(std::clamp(
						(oldSpeedY + (newSpeedY / 4)),
						-Ui::kMaxScrollAccelerated,
						+Ui::kMaxScrollAccelerated));
					speed.setX(std::clamp(
						(oldSpeedX + (newSpeedX / 4)),
						-Ui::kMaxScrollAccelerated,
						+Ui::kMaxScrollAccelerated));
				} else {
					speed = QPoint();
				}
			} else {
				// we average the speed to avoid strange effects with the last delta
				if (!speed.isNull()) {
					speed.setX(std::clamp(
						(speed.x() / 4) + (newSpeedX * 3 / 4),
						-Ui::kMaxScrollFlick,
						+Ui::kMaxScrollFlick));
					speed.setY(std::clamp(
						(speed.y() / 4) + (newSpeedY * 3 / 4),
						-Ui::kMaxScrollFlick,
						+Ui::kMaxScrollFlick));
				} else {
					speed = QPoint(newSpeedX, newSpeedY);
				}
			}
		}
	} else {
		prevPosValid = true;
	}
	speedTime = nowTime;
	prevPos = pos;
}

void ListWidget::touchUpdateSpeed() {
	UpdateTouchSpeed(
		_touchSpeed,
		_touchSpeedTime,
		_touchPrevPos,
		_touchPrevPosValid,
		_touchPos,
		_touchScrollState);
}

void ListWidget::touchResetSpeed() {
	_touchSpeed = QPoint();
	_touchPrevPosValid = false;
}

void ListWidget::touchDeaccelerate(int32 elapsed) {
	int32 x = _touchSpeed.x();
	int32 y = _touchSpeed.y();
	_touchSpeed.setX((x == 0)
		? x
		: (x > 0)
		? std::max(0, x - elapsed)
		: std::min(0, x + elapsed));
	_touchSpeed.setY((y == 0)
		? y
		: (y > 0)
		? std::max(0, y - elapsed)
		: std::min(0, y + elapsed));
}

void ListWidget::touchEvent(QTouchEvent *e) {
	const auto bridge = Tgw::TouchBridge();
	if (e->type() == QEvent::TouchCancel) { // cancel
		if (!_touchInProgress) return;
		_touchInProgress = false;
		_touchSelectTimer.cancel();
		_touchScroll = _touchSelect = false;
		_horizontalScrollLocked = false;
		_touchScrollState = Ui::TouchScrollState::Manual;
		_touchScrollTimer.cancel();
		touchResetSpeed();
		_touchMaybeSelecting = false;
		mouseActionCancel();
		_widgetTouch->cancel();
		_touchElastic.finish(true);
		return;
	}

	if (!e->points().isEmpty()) {
		_touchPrevPos = _touchPos;
		_touchPos = e->points().cbegin()->globalPosition().toPoint();
	}
	registerReadMetricsActivity();

	switch (e->type()) {
	case QEvent::TouchBegin: {
		_widgetSelection->dismiss();
		if (_menu) {
			e->accept();
			return; // ignore mouse press, that was hiding context menu
		}
		_widgetTouch->retire();
		if (_touchInProgress) return;
		if (e->points().isEmpty()) return;

		_touchInProgress = true;
		_horizontalScrollLocked = false;
		if (_touchScrollState == Ui::TouchScrollState::Auto) {
			sendingLandingUserScroll();
			_touchMaybeSelecting = false;
			_touchScrollState = Ui::TouchScrollState::Acceleration;
			_touchWaitingAcceleration = true;
			_touchAccelerationTime = crl::now();
			touchUpdateSpeed();
			_touchStart = _touchPos;
		} else {
			_touchScroll = false;
			if (!_widgetTouch->begin(_touchPos)) {
				_touchMaybeSelecting = true;
				_touchSelectTimer.callOnce(QApplication::startDragTime());
			}
		}
		_touchSelect = false;
		_touchStart = _touchPrevPos = _touchPos;
	} break;

	case QEvent::TouchUpdate: {
		if (!_touchInProgress) return;
		const auto widget = _widgetTouch->update(_touchPos);
		if (widget == false) {
			return;
		} else if (_touchSelect) {
			mouseActionUpdate(_touchPos);
		} else if (!_touchScroll
			&& widget.value_or((_touchPos - _touchStart).manhattanLength()
				>= QApplication::startDragDistance())) {
			_touchSelectTimer.cancel();
			_touchMaybeSelecting = false;
			_touchScroll = true;
			sendingLandingUserScroll();
			_touchElastic.start(_touchPos - _touchStart);
			touchUpdateSpeed();
		}
		if (_touchScroll) {
			if (_touchScrollState == Ui::TouchScrollState::Manual) {
				touchScrollUpdated(_touchPos);
			} else if (_touchScrollState == Ui::TouchScrollState::Acceleration) {
				touchUpdateSpeed();
				_touchAccelerationTime = crl::now();
				if (_touchSpeed.isNull()) {
					_touchScrollState = Ui::TouchScrollState::Manual;
				}
			}
		}
	} break;

	case QEvent::TouchEnd: {
		if (!_touchInProgress) {
			return;
		}
		_touchInProgress = false;
		auto weak = base::make_weak(this);
		const auto notMoved = (_touchPos - _touchStart).manhattanLength()
			< QApplication::startDragDistance();
		const auto widget = _widgetTouch->end(_touchPos);
		_touchScroll = widget.value_or(_touchScroll);
		if (_touchSelect) {
			if (notMoved || _touchMaybeSelecting.current()) {
				mouseActionFinish(_touchPos, Qt::RightButton);
				auto contextMenu = QContextMenuEvent(
					QContextMenuEvent::Mouse,
					mapFromGlobal(_touchPos),
					_touchPos);
				showContextMenu(&contextMenu, true);
			}
			_touchScroll = false;
		} else if (_touchScroll) {
			_touchElastic.release();
			if (!weak) {
				return;
			}
			if (_touchScrollState == Ui::TouchScrollState::Manual) {
				_touchScrollState = Ui::TouchScrollState::Auto;
				_touchPrevPosValid = false;
				_touchScrollTimer.callEach(15);
				_touchTime = crl::now();
			} else if (_touchScrollState == Ui::TouchScrollState::Auto) {
				_touchScrollState = Ui::TouchScrollState::Manual;
				_horizontalScrollLocked = false;
				_touchScroll = false;
				touchResetSpeed();
				_touchElastic.finish();
			} else if (_touchScrollState == Ui::TouchScrollState::Acceleration) {
				_touchScrollState = Ui::TouchScrollState::Auto;
				_touchWaitingAcceleration = false;
				_touchPrevPosValid = false;
			}
		} else if (notMoved && !widget) { // One short tap is like left mouse click.
			mouseActionStart(_touchPos, Qt::LeftButton, true);
			mouseActionFinish(_touchPos, Qt::LeftButton);
		}
		if (weak) {
			_touchSelectTimer.cancel();
			_touchMaybeSelecting = false;
			_touchSelect = false;
		}
	} break;
	}
}

void ListWidget::mouseMoveEvent(QMouseEvent *e) {
	const auto globalPosition = e->globalPosition().toPoint();
	static auto lastGlobalPosition = globalPosition;
	auto reallyMoved = (lastGlobalPosition != globalPosition);
	if (_middleClickAutoscroll.active()) {
		if (reallyMoved) {
			_mouseActive = true;
			lastGlobalPosition = globalPosition;
		}
		e->accept();
		return;
	}
	auto buttonsPressed = (e->buttons() & (Qt::LeftButton | Qt::MiddleButton));
	if (!buttonsPressed && _mouseAction != MouseAction::None) {
		mouseReleaseEvent(e);
	}
	if (reallyMoved) {
		_mouseActive = true;
		registerReadMetricsActivity();
		lastGlobalPosition = globalPosition;
		if (!buttonsPressed
			|| (_scrollDateLink
				&& ClickHandler::getPressed() == _scrollDateLink)) {
			keepScrollDateForNow();
		}
	}
	mouseActionUpdate(globalPosition);
}

void ListWidget::mouseReleaseEvent(QMouseEvent *e) {
	if (_middleClickAutoscroll.finishHold(e->button())) {
		e->accept();
		return;
	}
	if (_middleClickAutoscroll.active()) {
		_widgetTouch->mouseRelease(e->button());
		e->accept();
		return;
	}
	registerReadMetricsActivity();
	mouseActionFinish(e->globalPosition().toPoint(), e->button());
	_widgetTouch->mouseRelease(e->button());
	if (!rect().contains(e->pos())) {
		leaveEvent(e);
	}
}

void ListWidget::markReadMetricsStale() {
	_readMetricsStale = true;
	update();
}

void ListWidget::refreshReadMetricTags() {
	if (_readMetricsTracker) {
		_readMetricsTracker->refreshTags();
		markReadMetricsStale();
	}
}

void ListWidget::registerReadMetricsActivity() {
	if (_readMetricsTracker && countingReads()) {
		_readMetricsTracker->registerActivity();
	}
}

void ListWidget::touchScrollUpdated(const QPoint &screenPos) {
	_touchPos = screenPos;
	if (consumeScrollAction(
			_touchPos - _touchPrevPos,
			Qt::NoScrollPhase,
			_touchPos)) {
		_horizontalScrollLocked = true;
	} else if (!_horizontalScrollLocked) {
		if ((_touchPos - _touchPrevPos).y()) {
			Tgw::ListScroll::Input(this);
		}
		if (!_touchElastic.drag(_touchPos - _touchPrevPos)) {
			return;
		}
	}
	touchUpdateSpeed();
}

rpl::producer<bool> ListWidget::touchMaybeSelectingValue() const {
	return _touchMaybeSelecting.value();
}

void ListWidget::enterEventHook(QEnterEvent *e) {
	_mouseActive = true;
	mouseActionUpdate(QCursor::pos());
	return RpWidget::enterEventHook(e);
}

void ListWidget::leaveEventHook(QEvent *e) {
	if (_reactionsManager) {
		_reactionsManager->updateButton({ .cursorLeft = true });
	}
	if (_replyButtonManager) {
		_replyButtonManager->updateButton({});
	}
	if (const auto view = _overElement) {
		if (_overState.pointState != PointState::Outside) {
			repaintItem(view);
			_overState.pointState = PointState::Outside;
		}
	}
	ClickHandler::clearActive();
	Ui::Tooltip::Hide();
	if (!ClickHandler::getPressed() && _cursor != style::cur_default) {
		_cursor = style::cur_default;
		setCursor(_cursor);
	}
	_mouseActive = false;
	return RpWidget::leaveEventHook(e);
}

void ListWidget::updateDragSelection() {
	if (!_overState.itemId
		|| !_pressState.itemId
		|| hasSelectRestriction()) {
		clearDragSelection();
		return;
	} else if (_items.empty() || !_overElement || !_selectEnabled) {
		return;
	}
	const auto pressItem = session().data().message(_pressState.itemId);
	if (!pressItem) {
		return;
	}

	const auto overView = _overElement;
	const auto pressView = viewForItem(pressItem);
	const auto selectingUp = _delegate->listIsLessInOrder(
		overView->data(),
		pressItem);
	if (selectingUp != _dragSelectDirectionUp) {
		_dragSelectDirectionUp = selectingUp;
		_dragSelectAction = DragSelectAction::None;
	}
	const auto fromView = selectingUp ? overView : pressView;
	const auto tillView = selectingUp ? pressView : overView;
	const auto fromState = selectingUp ? _overState : _pressState;
	const auto tillState = selectingUp ? _pressState : _overState;
	updateDragSelection(fromView, fromState, tillView, tillState);
}

void ListWidget::onTouchSelect() {
	const auto bridge = Tgw::TouchBridge();
	_touchSelect = true;
	_touchMaybeSelecting = true;
	mouseActionStart(_touchPos, Qt::LeftButton, true);
}

void ListWidget::updateDragSelection(
		const Element *fromView,
		const MouseState &fromState,
		const Element *tillView,
		const MouseState &tillState) {
	Expects(fromView != nullptr || tillView != nullptr);

	const auto delta = QApplication::startDragDistance();

	const auto includeFrom = [&] (
			not_null<const Element*> view,
			const MouseState &state) {
		const auto bottom = view->height() - view->marginBottom();
		return (state.point.y() < bottom - delta);
	};
	const auto includeTill = [&] (
			not_null<const Element*> view,
			const MouseState &state) {
		const auto top = view->marginTop();
		return (state.point.y() >= top + delta);
	};
	const auto includeSingleItem = [&] (
			not_null<const Element*> view,
			const MouseState &state1,
			const MouseState &state2) {
		const auto top = view->marginTop();
		const auto bottom = view->height() - view->marginBottom();
		const auto y1 = std::min(state1.point.y(), state2.point.y());
		const auto y2 = std::max(state1.point.y(), state2.point.y());
		return (y1 < bottom - delta && y2 >= top + delta)
			? (y2 - y1 >= delta)
			: false;
	};

	const auto from = [&] {
		const auto result = fromView ? ranges::find(
			_items,
			fromView,
			[](auto view) { return view.get(); }) : end(_items);
		return (result == end(_items))
			? begin(_items)
			: (fromView == tillView || includeFrom(fromView, fromState))
			? result
			: (result + 1);
	}();
	const auto till = [&] {
		if (fromView == tillView) {
			return (from == end(_items))
				? from
				: includeSingleItem(fromView, fromState, tillState)
				? (from + 1)
				: from;
		}
		const auto result = tillView ? ranges::find(
			_items,
			tillView,
			[](auto view) { return view.get(); }) : end(_items);
		return (result == end(_items))
			? end(_items)
			: includeTill(tillView, tillState)
			? (result + 1)
			: result;
	}();
	if (from < till) {
		updateDragSelection(from, till);
	} else {
		clearDragSelection();
	}
}

void ListWidget::updateDragSelection(
		std::vector<not_null<Element*>>::const_iterator from,
		std::vector<not_null<Element*>>::const_iterator till) {
	Expects(from < till);

	const auto &groups = session().data().groups();
	const auto changeItem = [&](not_null<HistoryItem*> item, bool add) {
		const auto itemId = item->fullId();
		if (add) {
			_dragSelected.emplace(itemId);
		} else {
			_dragSelected.remove(itemId);
		}
	};
	const auto changeGroup = [&](not_null<HistoryItem*> item, bool add) {
		if (const auto group = groups.find(item)) {
			for (const auto &item : group->items) {
				if (!_delegate->listIsItemGoodForSelection(item)) {
					return;
				}
			}
			for (const auto &item : group->items) {
				changeItem(item, add);
			}
		} else if (_delegate->listIsItemGoodForSelection(item)) {
			changeItem(item, add);
		}
	};
	const auto changeView = [&](not_null<Element*> view, bool add) {
		if (!view->isHidden()) {
			changeGroup(view->data(), add);
		}
	};
	for (auto i = begin(_items); i != from; ++i) {
		changeView(*i, false);
	}
	for (auto i = from; i != till; ++i) {
		changeView(*i, true);
	}
	for (auto i = till; i != end(_items); ++i) {
		changeView(*i, false);
	}

	ensureDragSelectAction(from, till);
	update();
}

void ListWidget::ensureDragSelectAction(
		std::vector<not_null<Element*>>::const_iterator from,
		std::vector<not_null<Element*>>::const_iterator till) {
	if (_dragSelectAction != DragSelectAction::None) {
		return;
	}
	const auto start = _dragSelectDirectionUp ? (till - 1) : from;
	const auto startId = (*start)->data()->fullId();
	_dragSelectAction = _selected.contains(startId)
		? DragSelectAction::Deselecting
		: DragSelectAction::Selecting;
	if (!_wasSelectedText
		&& !_dragSelected.empty()
		&& _dragSelectAction == DragSelectAction::Selecting) {
		_wasSelectedText = true;
		setFocus();
	}
}

void ListWidget::clearDragSelection() {
	_dragSelectAction = DragSelectAction::None;
	if (!_dragSelected.empty()) {
		_dragSelected.clear();
		update();
	}
}

void ListWidget::mouseActionStart(
		const QPoint &globalPosition,
		Qt::MouseButton button,
		bool fromTouch) {
	mouseActionUpdate(globalPosition);
	if (button != Qt::LeftButton) {
		_widgetTouch->mousePress(button);
		return;
	}

	ClickHandler::pressed();
	_widgetSelection->press();
	if (_pressState != _overState) {
		if (_pressState.itemId != _overState.itemId) {
			repaintItem(_pressState.itemId);
		}
		_pressState = _overState;
		repaintItem(_overState.itemId);
	}
	_pressItemExact = _overItemExact;
	const auto pressElement = _overElement;

	_mouseAction = MouseAction::None;
	_pressWasInactive = Ui::WasInactivePress(window());
	if (_pressWasInactive) {
		Ui::MarkInactivePress(window(), false);
	}

	const auto pressed = ClickHandler::getPressed();
	if (pressed
		&& (!_overElement
			|| _overState.pointState == PointState::Outside
			|| !_overElement->allowTextSelectionByHandler(
				pressed,
				fromTouch))) {
		_mouseAction = MouseAction::PrepareDrag;
	} else if (inSelectionMode().inSelectionMode) {
		if (overSelectedItems()) {
			_mouseAction = MouseAction::PrepareDrag;
		} else if (!_pressWasInactive) {
			_mouseAction = MouseAction::PrepareSelect;
		}
	}
	if (_mouseAction == MouseAction::None && pressElement) {
		validateTrippleClickStartTime();
		TextState dragState;
		const auto startDistance = (globalPosition - _trippleClickPoint)
			.manhattanLength();
		const auto validStartPoint = startDistance
			< QApplication::startDragDistance();
		StateRequest request;
		request.flags |= Ui::Text::StateRequest::Flag::LookupSymbol;
		dragState = pressElement->textState(_pressState.point, request);
		if (_trippleClickStartTime != 0
			&& validStartPoint
			&& dragState.cursor == CursorState::Text) {
			_mouseTextAnchor = dragState;
			_mouseSelectType = TextSelectType::Paragraphs;
			setTextSelection(
				pressElement,
				pressElement->selectionFromStates(
					_mouseTextAnchor,
					dragState,
					HistoryView::MouseTextSelectType(
						_mouseSelectType,
						_mouseTextAnchor)));
			_mouseAction = MouseAction::Selecting;
			mouseActionUpdate();
			_trippleClickStartTime = crl::now();
		}
		if (_mouseSelectType != TextSelectType::Paragraphs) {
			if (isPressInSelectedText(pressElement, dragState)) {
				_mouseAction = MouseAction::PrepareDrag;
			} else if (!_pressWasInactive) {
				if (requiredToStartDragging(pressElement)
					&& _pressState.pointState != PointState::Outside) {
					_mouseAction = MouseAction::PrepareDrag;
				} else if (!hasSelectedItems()
					&& _overState.pointState != PointState::Outside) {
					_mouseTextAnchor = dragState;
					setTextSelection(
						pressElement,
						pressElement->selectionFromStates(
							_mouseTextAnchor,
							dragState,
							_mouseSelectType));
					_mouseAction = MouseAction::Selecting;
				} else if (!hasSelectRestriction()) {
					_mouseAction = MouseAction::PrepareSelect;
				}
			}
		}
	}
	if (!pressElement) {
		_mouseAction = MouseAction::None;
	} else if (_mouseAction == MouseAction::None) {
		mouseActionCancel();
	}
}

StateRequest ListWidget::rowTextStateRequest() const {
	auto result = StateRequest();
	if (_mouseAction == MouseAction::Selecting) {
		result.flags |= Ui::Text::StateRequest::Flag::LookupSymbol;
	}
	if (base::IsAltPressed()) {
		result.flags &= ~Ui::Text::StateRequest::Flag::LookupLink;
	}
	return result;
}

Reactions::ButtonParameters ListWidget::reactionButtonParameters(
		not_null<const Element*> view,
		QPoint position,
		const TextState &reactionState) const {
	if (!_useCornerReaction) {
		return {};
	}
	const auto top = itemTop(view);
	if (top < 0
		|| !view->data()->canReact()
		|| _mouseAction == MouseAction::Dragging
		|| inSelectionMode().inSelectionMode) {
		return {};
	}
	auto result = view->reactionButtonParameters(
		position,
		reactionState
	).translated({ 0, top });
	result.visibleTop = _visibleTop;
	result.visibleBottom = _visibleBottom;
	result.globalPointer = _mousePosition;
	return result;
}

ReplyButton::ButtonParameters ListWidget::replyButtonParameters(
		not_null<const Element*> view,
		QPoint position,
		const TextState &replyState) const {
	if (!_useCornerReply) {
		return {};
	}
	const auto top = itemTop(view);
	if (top < 0
		|| _mouseAction == MouseAction::Dragging
		|| inSelectionMode().inSelectionMode) {
		return {};
	}
	auto result = view->replyButtonParameters(
		position,
		replyState
	).translated({ 0, top });
	result.visibleTop = _visibleTop;
	result.visibleBottom = _visibleBottom;
	result.globalPointer = _mousePosition;
	return result;
}

void ListWidget::mouseActionUpdate(const QPoint &globalPosition) {
	_mousePosition = globalPosition;
	mouseActionUpdate();
}

void ListWidget::mouseActionCancel() {
	_pressState = MouseState();
	_pressItemExact = nullptr;
	_mouseAction = MouseAction::None;
	_mouseTextAnchor = TextState();
	clearDragSelection();
	_wasSelectedText = false;
	_selectScroll.cancel();
}

void ListWidget::mouseActionFinish(
		const QPoint &globalPosition,
		Qt::MouseButton button) {
	mouseActionUpdate(globalPosition);

	auto pressState = base::take(_pressState);
	const auto pressExact = base::take(_pressItemExact);
	const auto pressExactId = pressExact ? pressExact->fullId() : FullMsgId();
	repaintItem(pressState.itemId);

	const auto toggleByHandler = [&](const ClickHandlerPtr &handler) {
		// If we are in selecting items mode perhaps we want to
		// toggle selection instead of activating the pressed link.
		return _overElement
			&& _overElement->toggleSelectionByHandlerClick(handler);
	};

	const auto wasPressed = bool(ClickHandler::getPressed());
	auto activated = ClickHandler::unpressed();
	_widgetSelection->release();
	if (const auto view = Element::HoveredLink()) {
		if (wasPressed && !activated && view == _overElement) {
			view->updatePressed(_overState.point);
		}
	}
	auto simpleSelectionChange = pressState.itemId
		&& !_pressWasInactive
		&& (button != Qt::RightButton)
		&& (_mouseAction == MouseAction::PrepareSelect
			|| _mouseAction == MouseAction::PrepareDrag);
	auto needItemSelectionToggle = simpleSelectionChange
		&& (!activated || toggleByHandler(activated))
		&& inSelectionMode().inSelectionMode;
	auto needTextSelectionClear = simpleSelectionChange
		&& hasSelectedText();

	_wasSelectedText = false;

	if (_mouseAction == MouseAction::Dragging || needItemSelectionToggle) {
		activated = nullptr;
	} else if (activated) {
		auto context = prepareClickHandlerContext(pressState.itemId);
		if (_context != Context::ChatPreview) {
			const auto scroll = _delegate->listScrollArea();
			context.preview = _linkPreview.handlers(
				this,
				scroll,
				controllerOrNull(),
				_delegate->listSendDestination(),
				globalPosition);
		}
		mouseActionCancel();
		context.exactItemId = pressExactId;
		ActivateClickHandler(window(), activated, {
			button,
			QVariant::fromValue(context)
		});
		return;
	}
	if (needItemSelectionToggle) {
		if (const auto item = session().data().message(pressState.itemId)) {
			clearTextSelection();
			if (pressState.pointState == PointState::GroupPart) {
				changeSelection(
					_selected,
					_overItemExact ? _overItemExact : item,
					SelectAction::Invert);
			} else {
				changeSelectionAsGroup(
					_selected,
					item,
					SelectAction::Invert);
			}
			pushSelectedItems();
		}
	} else if (needTextSelectionClear) {
		clearTextSelection();
	} else if (simpleSelectionChange
		&& _mouseCursorState == CursorState::Date
		&& !hasSelectRestriction()) {
		if (const auto item = session().data().message(pressState.itemId)) {
			if (_delegate->listIsItemGoodForSelection(item)) {
				clearTextSelection();
				changeSelectionAsGroup(
					_selected,
					item,
					SelectAction::Select);
				pushSelectedItems();
				update();
			}
		}
	} else if (_mouseAction == MouseAction::Selecting) {
		if (!_dragSelected.empty()) {
			applyDragSelection();
		} else if (_selectedTextItem && !_pressWasInactive) {
			if (_selectedTextSelection.empty()) {
				clearTextSelection();
				_delegate->listWindowSetInnerFocus();
			}
		}
	}
	// A mouse action replaces whatever range the keyboard was building,
	// the next Shift+arrow re-anchors at the focused row.
	_accessibilitySelectionAnchor = nullptr;
	_mouseAction = MouseAction::None;
	_mouseSelectType = TextSelectType::Letters;
	_mouseTextAnchor = TextState();
	_selectScroll.cancel();
	_delegate->listTextSelectionUpdated();

	if (QGuiApplication::clipboard()->supportsSelection()
		&& _selectedTextItem
		&& !_selectedTextSelection.empty()
		&& !hasCopyRestriction(_selectedTextItem)) {
		TextUtilities::SetClipboardText(_selectedText, QClipboard::Selection);
	}
}

ClickHandlerContext ListWidget::prepareClickHandlerContext(FullMsgId id) {
	return {
		.itemId = id,
		.elementDelegate = [weak = base::make_weak(this)] {
			return (ElementDelegate*)weak.get();
		},
		.sessionWindow = base::make_weak(controllerOrNull()),
	};
}

ClickContext ListWidget::prepareClickContext(
		Qt::MouseButton button,
		FullMsgId itemId) {
	return {
		button,
		QVariant::fromValue(prepareClickHandlerContext(itemId)),
	};
}

int ListWidget::SelectionViewOffset(
		not_null<const ListWidget*> inner,
		not_null<const Element*> view) {
	if (inner->_lastInSelectionMode) {
		const auto translation
			= Element::AdditionalSpaceForSelectionCheckbox(view);
		const auto progress = inner->_inSelectionModeAnimation.value(1.);
		return translation * progress;
	}
	return 0;
}


void ListWidget::mouseActionUpdate() {
	if (!_mouseActive && !window()->isActiveWindow()) {
		return;
	}

	auto mousePosition = mapFromGlobal(_mousePosition);
	auto point = QPoint(
		std::clamp(mousePosition.x(), 0, width()),
		std::clamp(mousePosition.y(), _visibleTop, _visibleBottom));

	// Voice message seek support.
	if (_pressState.pointState != PointState::Outside
		&& ClickHandler::getPressed()) {
		if (const auto item = session().data().message(_pressState.itemId)) {
			if (const auto view = viewForItem(item)) {
				auto adjustedPoint = mapPointToItem(mousePosition, view);
				view->updatePressed(adjustedPoint);
			}
		}
	}
	_widgetSelection->update();

	auto underParameters = Reactions::ButtonParameters();
	const auto underButton = stateUnderReactionButton(
		point,
		&underParameters);
	const auto textWins = underButton.state.overMessageText
		&& (underButton.state.link
			|| !(underButton.request->flags
				& Ui::Text::StateRequest::Flag::LookupLink));
	const auto reactionState = _reactionsManager
		? _reactionsManager->buttonTextState(point, textWins)
		: TextState();
	const auto reactionItem = session().data().message(reactionState.itemId);
	const auto reactionView = viewForItem(reactionItem);
	const auto replyBtnState = (_replyButtonManager && !reactionView)
		? _replyButtonManager->buttonTextState(point)
		: TextState();
	const auto replyBtnItem = session().data().message(replyBtnState.itemId);
	const auto replyBtnView = viewForItem(replyBtnItem);
	const auto aboutView = (_aboutView
		&& _aboutView->view()
		&& point.y() >= _aboutView->top
		&& point.y() < _aboutView->top + _aboutView->view()->height())
		? _aboutView->view()
		: nullptr;
	const auto view = reactionView
		? reactionView
		: replyBtnView
		? replyBtnView
		: aboutView
		? aboutView
		: underButton.view
		? *underButton.view
		: strictFindItemByY(point.y());
	const auto item = view ? view->data().get() : nullptr;
	const auto itemPoint = mapPointToItem(point, view);
	_overState = MouseState(
		item ? item->fullId() : FullMsgId(),
		view ? view->height() : 0,
		itemPoint,
		view ? view->pointState(itemPoint) : PointState::Outside);
	_overItemExact = nullptr;
	const auto viewChanged = (_overElement != view);
	if (viewChanged) {
		repaintItem(_overElement);
		_overElement = view;
		repaintItem(_overElement);
	}
	if (_reactionsManager) {
		const auto calculated = view
			&& (underButton.view == view)
			&& view->bubbleless()
			&& !reactionState.itemId;
		auto parameters = calculated
			? underParameters
			: view
			? reactionButtonParameters(
				view,
				itemPoint,
				reactionState)
			: Reactions::ButtonParameters();
		parameters.textWins = textWins;
		_reactionsManager->updateButton(parameters);
	}
	if (_replyButtonManager) {
		_replyButtonManager->updateButton(view
			? replyButtonParameters(view, itemPoint, replyBtnState)
			: ReplyButton::ButtonParameters());
	}
	if (viewChanged && view) {
		_reactionsItem = item;
	}

	TextState dragState;
	auto lnkhost = (ClickHandlerHost*)nullptr;
	auto inTextSelection = (_overState.pointState != PointState::Outside)
		&& (_overState.itemId == _pressState.itemId)
		&& hasSelectedText();
	auto dragStateUserpicItemId = FullMsgId();
	const auto overReplyBtn = replyBtnView && replyBtnState.link;
	const auto overReaction = reactionView && reactionState.link;
	if (overReaction) {
		dragState = reactionState;
		lnkhost = reactionView;
	} else if (overReplyBtn) {
		dragState = replyBtnState;
		lnkhost = _replyButtonManager.get();
	} else if (view) {
		auto cursorDeltaLength = [&] {
			auto cursorDelta = (_overState.point - _pressState.point);
			return cursorDelta.manhattanLength();
		};
		auto dragStartLength = [] {
			return QApplication::startDragDistance();
		};
		if (_overState.itemId != _pressState.itemId
			|| cursorDeltaLength() >= dragStartLength()) {
			if (_mouseAction == MouseAction::PrepareDrag) {
				_mouseAction = MouseAction::Dragging;
				InvokeQueued(this, [this] { performDrag(); });
			} else if (_mouseAction == MouseAction::PrepareSelect) {
				_mouseAction = MouseAction::Selecting;
			}
		}
		const auto request = rowTextStateRequest();
		if (_mouseAction != MouseAction::Selecting) {
			inTextSelection = false;
		}

		const auto dateHeight = st::msgServicePadding.bottom()
			+ st::msgServiceFont->height
			+ st::msgServicePadding.top();
		const auto scrollDateOpacity = _scrollDateOpacity.value(_scrollDateShown ? 1. : 0.);
		enumerateDates([&](not_null<Element*> view, int itemtop, int dateTop) {
			// stop enumeration if the date is above our point
			if (dateTop + dateHeight <= point.y()) {
				return false;
			}

			const auto displayDate = view->displayDate();
			auto dateInPlace = displayDate;
			if (dateInPlace) {
				const auto correctDateTop = itemtop + st::msgServiceMargin.top();
				dateInPlace = (dateTop < correctDateTop + dateHeight);
			}

			// stop enumeration if we've found a date under the cursor
			if (dateTop <= point.y()) {
				auto opacity = (dateInPlace/* || noFloatingDate*/) ? 1. : scrollDateOpacity;
				if (opacity > 0.) {
					auto dateWidth = 0;
					if (const auto date = view->Get<HistoryView::DateBadge>()) {
						dateWidth = date->width;
					} else {
						dateWidth = st::msgServiceFont->width(langDayOfMonthFull(view->dateTime().date()));
					}
					dateWidth += st::msgServicePadding.left() + st::msgServicePadding.right();
					auto dateLeft = st::msgServiceMargin.left();
					auto maxwidth = view->width();
					if (_isChatWide) {
						maxwidth = std::min(
							maxwidth,
							int32(st::msgMaxWidth
								+ 2 * st::msgPhotoSkip
								+ 2 * st::msgMargin.left()));
					}
					auto widthForDate = maxwidth - st::msgServiceMargin.left() - st::msgServiceMargin.left();

					dateLeft += (widthForDate - dateWidth) / 2;

					if (point.x() >= dateLeft && point.x() < dateLeft + dateWidth) {
						_delegate->listUpdateDateLink(_scrollDateLink, view);
						dragState = TextState(
							nullptr,
							_scrollDateLink);
						_overItemExact = session().data().message(dragState.itemId);
						lnkhost = view;
					}
				}
				return false;
			}
			return true;
		});
		if (!dragState.link) {
			enumerateForumThreadBars([&](not_null<Element*> view, int itemtop, int barTop) {
				// stop the enumeration if the bar is above our point
				if (barTop + dateHeight <= point.y()) {
					return false;
				}

				// stop enumeration if we've found a bar under the cursor
				if (barTop <= point.y()) {
					auto barWidth = 0;
					if (const auto bar = view->Get<ForumThreadBar>()) {
						if (bar->thread.get() == view->history()) {
							return false;
						}
						barWidth = bar->width;
					} else {
						barWidth = _forumThreadBarWidth;
					}
					auto barLeft = st::msgServiceMargin.left();
					auto maxwidth = view->width();
					if (_isChatWide) {
						maxwidth = std::min(
							maxwidth,
							int32(st::msgMaxWidth
								+ 2 * st::msgPhotoSkip
								+ 2 * st::msgMargin.left()));
					}
					auto widthForBar = maxwidth - st::msgServiceMargin.left() - st::msgServiceMargin.left();

					barLeft += (widthForBar - barWidth) / 2;

					if (point.x() >= barLeft && point.x() < barLeft + barWidth) {
						const auto item = view->data();
						if (!_forumThreadBarLink) {
							_forumThreadBarLink = std::make_shared<Window::ForumThreadClickHandler>(item);
						} else {
							static_cast<Window::ForumThreadClickHandler*>(
								_forumThreadBarLink.get())->update(item);
						}
						dragState = TextState(
							nullptr,
							_forumThreadBarLink);
						_overItemExact = session().data().message(dragState.itemId);
						lnkhost = view;
					}
				}
				return true;
			});
		}
		if (!dragState.link) {
			const auto resolved = underButton.request
				&& (underButton.view == view)
				&& (underButton.request->flags == request.flags);
			dragState = resolved
				? underButton.state
				: view->textState(itemPoint, request);
			_overItemExact = session().data().message(dragState.itemId);
			lnkhost = view;
			const auto overUserpic = [&](not_null<Element*> view) {
				dragState = TextState(nullptr, view->fromPhotoLink());
				dragState.cursor = CursorState::FromPhoto;
				dragStateUserpicItemId = view->data()->fullId();
				_overItemExact = nullptr;
				lnkhost = view;
			};
			if (!dragState.link && view->bubbleless()) {
				if (view->hasPlainNameLine()
					&& view->plainUserpicGeometry().contains(itemPoint)) {
					overUserpic(view);
				}
			} else if (!dragState.link
				&& itemPoint.x() >= st::historyPhotoLeft
				&& itemPoint.x() < st::historyPhotoLeft + st::msgPhotoSize
				&& view->hasFromPhoto()) {
				enumerateUserpics([&](not_null<Element*> view, QRect geometry) {
					// stop enumeration if the userpic is below our point
					if (geometry.y() > point.y()) {
						return false;
					}

					// stop enumeration if we've found a userpic under the cursor
					if (geometry.contains(itemPoint.x(), point.y())) {
						overUserpic(view);
						return false;
					}
					return true;
				});
			}
		}
	}
	const auto lnkChanged = ClickHandler::setActive(dragState.link, lnkhost);
	_overSenderUserpicItemId = dragStateUserpicItemId;
	if (lnkChanged || dragState.cursor != _mouseCursorState) {
		Ui::Tooltip::Hide();
	}
	if (dragState.link
		|| dragState.cursor == CursorState::Date
		|| dragState.cursor == CursorState::Forwarded
		|| dragState.cursor == CursorState::FromPhoto
		|| dragState.customTooltip) {
		Ui::Tooltip::Show(1000, this);
	}

	if (_mouseAction == MouseAction::None) {
		_mouseCursorState = dragState.cursor;
		auto cursor = computeMouseCursor();
		if (_cursor != cursor) {
			setCursor((_cursor = cursor));
		}
	} else if (view) {
		if (_mouseAction == MouseAction::Selecting) {
			if (inTextSelection) {
				setTextSelection(
					view,
					view->selectionFromStates(
						_mouseTextAnchor,
						dragState,
						HistoryView::MouseTextSelectType(
							_mouseSelectType,
							_mouseTextAnchor)));
				clearDragSelection();
			} else if (_pressState.itemId) {
				updateDragSelection();
			}
		} else if (_mouseAction == MouseAction::Dragging) {
		}
	}

	if (view && !ClickHandler::getPressed()) {
		view->updatePressed(itemPoint);
	}

	if (_mouseAction == MouseAction::Selecting) {
		_selectScroll.checkDeltaScroll(
			mousePosition,
			_visibleTop,
			_visibleBottom);
	} else {
		_selectScroll.cancel();
	}
}

style::cursor ListWidget::computeMouseCursor() const {
	if (ClickHandler::getPressed()
		|| (ClickHandler::getActive()
			&& _mouseCursorState != CursorState::Default)) {
		return style::cur_pointer;
	} else if (!hasSelectedItems()
		&& (_mouseCursorState == CursorState::Text)) {
		return style::cur_text;
	}
	return style::cur_default;
}

std::unique_ptr<QMimeData> ListWidget::prepareDrag() {
	if (_mouseAction != MouseAction::Dragging) {
		return nullptr;
	}
	auto pressedHandler = ClickHandler::getPressed();
	if (dynamic_cast<VoiceSeekClickHandler*>(pressedHandler.get())
		|| hasCopyRestriction()) {
		return nullptr;
	}

	const auto pressedItem = session().data().message(_pressState.itemId);
	const auto pressedView = viewForItem(pressedItem);
	const auto uponSelected = pressedView && isInsideSelection(
		pressedView,
		_pressItemExact ? _pressItemExact : pressedItem,
		_pressState);
	if (uponSelected && hasCopyRestrictionForSelected()) {
		return nullptr;
	}

	auto urls = QList<QUrl>();
	const auto selectedText = [&] {
		if (uponSelected) {
			return getSelectedText();
		} else if (pressedHandler) {
			//if (!sel.isEmpty() && sel.at(0) != '/' && sel.at(0) != '@' && sel.at(0) != '#') {
			//	urls.push_back(QUrl::fromEncoded(sel.toUtf8())); // Google Chrome crashes in Mac OS X O_o
			//}
			return TextForMimeData::Simple(pressedHandler->dragText());
		}
		return TextForMimeData();
	}();
	const auto canForwardAll = [&] {
		for (const auto &[itemId, data] : _selected) {
			if (!data.canForward) {
				return false;
			}
		}
		return true;
	};
	const auto forwardSelection = uponSelected
		&& (_selected.size() == 1 || !_delegate->listAllowsDragForward())
		&& !_selected.empty()
		&& canForwardAll();
	if (auto mimeData = TextUtilities::MimeDataFromText(selectedText)) {
		clearDragSelection();
		_selectScroll.cancel();

		if (!urls.isEmpty()) {
			mimeData->setUrls(urls);
		}
		if (forwardSelection) {
			session().data().setMimeForwardIds(
				mimeData.get(),
				collectSelectedIds());
		}
		return mimeData;
	} else if (pressedView) {
		auto forwardIds = MessageIdsList();
		const auto exactItem = _pressItemExact
			? _pressItemExact
			: pressedItem;
		if (hasCopyRestriction(exactItem)) {
			return nullptr;
		}
		if (forwardSelection) {
			forwardIds = collectSelectedIds();
		} else if (_mouseCursorState == CursorState::Date) {
			if (_overElement->data()->allowsForward()) {
				forwardIds = session().data().itemOrItsGroup(
					_overElement->data());
			}
		} else if (_pressState.pointState == PointState::GroupPart) {
			if (exactItem->allowsForward()) {
				forwardIds = MessageIdsList(1, exactItem->fullId());
			}
		} else if (const auto media = pressedView->media()) {
			if (pressedView->data()->allowsForward()
				&& media->dragItemByHandler(pressedHandler)) {
				forwardIds = MessageIdsList(1, exactItem->fullId());
			}
		}

		auto photoData = PhotoDragData();
		if (pressedHandler) {
			const auto lnkDocument = reinterpret_cast<DocumentData*>(
				pressedHandler->property(
					kDocumentLinkMediaProperty).toULongLong());
			if (lnkDocument) {
				const auto filepath = lnkDocument->filepath(true);
				if (!filepath.isEmpty()) {
					urls.push_back(QUrl::fromLocalFile(filepath));
				}
			}
			const auto lnkPhoto = reinterpret_cast<PhotoData*>(
				pressedHandler->property(
					kPhotoLinkMediaProperty).toULongLong());
			if (lnkPhoto) {
				photoData = PreparePhotoDragData(lnkPhoto);
			}
		}

		auto result = std::make_unique<QMimeData>();
		const auto hasText = !uponSelected
			&& (_mouseCursorState == CursorState::Date)
			&& FillDragMimeWithMessageText(result.get(), exactItem);
		if (!hasText
			&& forwardIds.empty()
			&& urls.isEmpty()
			&& photoData.image.isNull()) {
			return nullptr;
		}

		if (!forwardIds.empty()) {
			session().data().setMimeForwardIds(
				result.get(),
				std::move(forwardIds));
		}
		if (!urls.isEmpty()) {
			result->setUrls(urls);
		}
		FillDragMimeWithPhoto(result.get(), std::move(photoData));
		return result;
	}
	return nullptr;
}

void ListWidget::performDrag() {
	// Fades started below must tick inside the drag's nested event loop.
	Ui::Animations::Manager::SetScheduleWithInvokeQueued(true);
	const auto guard = gsl::finally([] {
		Ui::Animations::Manager::SetScheduleWithInvokeQueued(false);
	});
	if (auto mimeData = prepareDrag()) {
		// This call enters event loop and can destroy any QObject.
		if (_reactionsManager) {
			_reactionsManager->updateButton({});
		}
		if (_replyButtonManager) {
			_replyButtonManager->updateButton({});
		}
		_delegate->listLaunchDrag(
			std::move(mimeData),
			crl::guard(this, [=] { mouseActionUpdate(QCursor::pos()); }));
	}
}

int ListWidget::itemTop(not_null<const Element*> view) const {
	if (_aboutView && view == _aboutView->view()) {
		return _aboutView->top;
	}
	return _itemsTop + view->y();
}

const std::vector<Ui::CollapseGap> &ListWidget::collapseGaps() const {
	static const auto kNone = std::vector<Ui::CollapseGap>();
	return _thanosController ? _thanosController->renderGaps() : kNone;
}

int ListWidget::collapseGapsTotal() const {
	auto result = 0;
	for (const auto &gap : collapseGaps()) {
		result += gap.height;
	}
	return result;
}

AboutView *ListWidget::aboutView() const {
	return _aboutView ? _aboutView : _delegate->listAboutView();
}

int ListWidget::countBottomPadding() const {
	if (_botThreadButton) {
		return st::historyPaddingBottom + _botThreadButton->reservedHeight();
	}
	const auto about = aboutView();
	return (about && about->view() && !about->aboveHistory())
		? std::max(st::historyPaddingBottom, about->height)
		: st::historyPaddingBottom;
}

int ListWidget::countItemsTop() const {
	const auto full = _itemsHeight
		+ collapseGapsTotal()
		+ countBottomPadding();
	const auto result = std::max(
		(_minHeight > full) ? (_minHeight - full) : 0,
		keptRoom());
	const auto about = aboutView();
	return (about && about->view() && about->aboveHistory())
		? std::max(result, about->height)
		: result;
}

void ListWidget::setItemsTop(int top) {
	if (_botThreadButton) {
		_botThreadButton->place(
			_itemsWidth,
			top + _itemsHeight + _itemsRevealHeight + collapseGapsTotal(),
			_isChatWide);
	}
	if (_itemsTop != top) {
		if (_thanosController) {
			_thanosController->shiftGaps(top - _itemsTop);
		}
		_itemsTop = top;
	}
	const auto about = aboutView();
	if (about && about->view()) {
		if (about->aboveHistory()) {
			about->top = std::min(
				_itemsTop - about->height,
				std::max(0, (_minHeight - about->height) / 2));
		} else {
			about->top = std::max(
				std::max(0, (_minHeight - about->height) / 2),
				_itemsTop + _itemsHeight + collapseGapsTotal());
		}
	}
}

void ListWidget::collapseGapsUpdated() {
	const auto gapTotal = collapseGapsTotal();
	setItemsTop(countItemsTop());
	const auto nowHeight = _itemsTop
		+ _itemsHeight
		+ gapTotal
		+ countBottomPadding();
	if (height() != nowHeight) {
		resize(width(), nowHeight);
	}
	update();
}


void ListWidget::setupThanosEffect() {
	if (!_delegate->listThanosEffectEnabled()) {
		return;
	}
	const auto scroll = _delegate->listScrollArea();
	if (!scroll) {
		return;
	}
	_thanosController = std::make_unique<Ui::ThanosEffectController>(
		_session,
		Ui::ThanosEffectController::Delegate{
			.viewForItem = [=](not_null<const HistoryItem*> item)
					-> HistoryView::Element* {
				const auto i = _views.find(item);
				return (i != end(_views))
					? i->second.get()
					: nullptr;
			},
			.itemTop = [=](not_null<const HistoryView::Element*> view) {
				return itemTop(view);
			},
			.visibleAreaTop = [=] { return _visibleTop; },
			.visibleAreaBottom = [=] { return _visibleBottom; },
			.contentWidth = [=] { return width(); },
			.contentHeight = [=] { return _itemsHeight; },
			.preparePaintContext = [=](QRect clip) {
				return preparePaintContext(clip);
			},
			.window = [=]() -> QWidget* { return window(); },
			.scrollTop = [=] { return scroll->scrollTop(); },
			.scrollTopMax = [=] { return scroll->scrollTopMax(); },
			.scrollWidget = [=]() -> not_null<QWidget*> {
				return scroll;
			},
			.scrollToY = [=](int y) {
				_delegate->listScrollTo(y);
			},
			.collapseGapsUpdated = [=] { collapseGapsUpdated(); },
		},
		lifetime());
}

Fn<bool(QRect)> ListWidget::elementEmojiRepaint(
		not_null<const Element*> view,
		const QPainter &p) const {
	const auto origin = QTransform::fromTranslate(0, itemTop(view));
	if (p.device() != this
		|| p.worldTransform() != origin
		|| !collapseGaps().empty()) {
		return nullptr;
	}
	const auto size = QSize(view->width(), view->height());
	return [=](QRect rect) {
		if (view->pendingResize()
			|| size != QSize(view->width(), view->height())
			|| !collapseGaps().empty()) {
			return false;
		}
		view->repaint(rect);
		return true;
	};
}

void ListWidget::repaintItem(const Element *view) {
	if (!view) {
		return;
	}
	const auto top = itemTop(view);
	const auto range = view->verticalRepaintRange();
	update(0, top + range.top, width(), range.height);
	const auto id = view->data()->fullId();
	const auto area = _reactionsManager
		? _reactionsManager->lookupEffectArea(id)
		: std::nullopt;
	if (area) {
		update(*area);
	}
}

void ListWidget::repaintItem(const Element *view, QRect rect) {
	if (rect.isNull()) {
		return repaintItem(view);
	}
	if (!view) {
		return;
	}
	const auto top = itemTop(view);
	update(rect.translated(0, top));
}

void ListWidget::repaintItem(FullMsgId itemId) {
	if (const auto view = viewForItem(itemId)) {
		repaintItem(view);
	}
}

void ListWidget::resizeItem(not_null<Element*> view) {
	const auto index = ranges::find(_items, view) - begin(_items);
	if (index < int(_items.size())) {
		refreshAttachmentsAtIndex(index);
	}
}

void ListWidget::refreshAttachmentsAtIndex(int index) {
	Expects(index >= 0 && index < _items.size());

	const auto from = [&] {
		if (_bubblelessIncoming) {
			return refreshPlainRunStart(index);
		}
		for (auto i = index; i != 0;) {
			if (!_items[--i]->isHidden()) {
				return i;
			}
		}
		return refreshFirstShown();
	}();
	const auto till = [&] {
		const auto count = int(_items.size());
		for (auto i = std::max(from, index) + 1; i < count; ++i) {
			if (!_items[i]->isHidden()) {
				return i + 1;
			}
		}
		return count;
	}();
	refreshAttachmentsFromTill(from, till);
}

void ListWidget::refreshAttachmentsFromTill(int from, int till) {
	Expects(from >= 0 && from <= till && till <= int(_items.size()));

	const auto guard = gsl::finally([&] {
		updateSize();
	});
	if (from == till) {
		return;
	}
	const auto hidesDates = HidesDates(_context);
	const auto showBars = _delegate->listShowForumThreadBars();
	const auto previousShown = [&]() -> Element* {
		for (auto i = from; i != 0;) {
			const auto view = _items[--i].get();
			if (!view->isHidden()) {
				return view;
			}
		}
		return nullptr;
	};
	const auto count = int(_items.size());
	auto view = _items[from].get();
	view->refreshForumThreadBar(previousShown(), showBars);
	auto run = startPlainRun(view);
	auto i = from + 1;
	for (; i != count && (i < till || run.mayMove); ++i) {
		const auto next = _items[i].get();
		if (next->isHidden()) {
			next->refreshForumThreadBar(nullptr, showBars);
			next->setDisplayDate(false);
		} else {
			next->refreshForumThreadBar(view, showBars);
			const auto viewDate = view->dateTime();
			const auto nextDate = next->dateTime();
			next->setDisplayDate(!hidesDates
				&& (nextDate.date() != viewDate.date()
					|| view->data()->hideDisplayDate()));
			const auto attached = continuePlainRun(
				run,
				view,
				next,
				next->computeIsAttachToPrevious(view));
			next->setAttachToPrevious(attached, view);
			view->setAttachToNext(attached, next);
			view = next;
		}
	}
	if (i == count) {
		view->setAttachToNext(false);
	}
}

void ListWidget::viewHeightAdjusted(not_null<Element*> view) {
	const auto i = ranges::find(_items, view);
	if (i == end(_items)) {
		return;
	}
	auto next = i + 1;
	const auto was = (next != end(_items))
		? (*next)->y()
		: _itemsHeight;
	const auto now = view->y() + view->height();
	const auto delta = now - was;
	for (; next != end(_items); ++next) {
		(*next)->setY((*next)->y() + delta);
	}
	_itemsHeight += delta;
	setItemsTop(countItemsTop());
	resize(
		width(),
		_itemsTop
			+ _itemsHeight
			+ collapseGapsTotal()
			+ countBottomPadding());
	restoreScrollPosition();
	updateVisibleTopItem();
	update();
}

void ListWidget::refreshItem(not_null<const Element*> view) {
	const auto i = ranges::find(_items, view);
	const auto index = i - begin(_items);
	if (index < int(_items.size())) {
		const auto item = view->data();
		const auto was = [&]() -> std::unique_ptr<Element> {
			if (const auto i = _views.find(item); i != end(_views)) {
				auto result = std::move(i->second);
				_views.erase(i);
				return result;
			}
			return nullptr;
		}();
		const auto &[i, ok] = _views.emplace(
			item,
			item->createView(this, was.get()));
		const auto now = i->second.get();
		_items[index] = now;

		viewReplaced(view, i->second.get());

		refreshAttachmentsAtIndex(index);
	}
}

void ListWidget::showItemHighlight(not_null<HistoryItem*> item) {
	const auto history = _delegate->listTranslateHistory();
	if (history && item->history() != history) {
		return;
	} else if (!history && !viewForItem(item)) {
		return;
	}
	const auto position = item->position();
	auto params = Window::SectionShow{
		Window::SectionShow::Way::Forward
	};
	params.animated = anim::type::normal;
	if (!showAtPositionNow(position, params, nullptr)) {
		showAroundPosition(position, [=, this] {
			return showAtPositionNow(position, params, nullptr);
		});
	}
}

void ListWidget::aboutViewReplaced(const Element *was) {
	if (was) {
		viewReplaced(was, nullptr);
	}
}

void ListWidget::viewReplaced(not_null<const Element*> was, Element *now) {
	invalidateAccessibleElements();
	if (_activeColumnsView == was.get()) {
		_activeColumnsView = nullptr;
		_activeColumns.clear();
	}
	if (_overlayHost) {
		_overlayHost->viewGone(was);
	}
	_emojiInteractions->viewRemoved(was);
	if (_visibleTopItem == was) _visibleTopItem = now;
	if (_scrollDateLastItem == was) _scrollDateLastItem = now;
	if (_overElement == was) _overElement = now;
	if (_bar.element == was.get()) {
		const auto bar = _bar.element->Get<UnreadBar>();
		_bar.element = now;
		if (now && bar) {
			_bar.element->createUnreadBar(_barText.value());
		}
	}
	const auto i = _itemRevealPending.find(was);
	if (i != end(_itemRevealPending)) {
		_itemRevealPending.erase(i);
		if (now) {
			_itemRevealPending.emplace(now);
		}
	}
	const auto j = _itemRevealAnimations.find(was);
	if (j != end(_itemRevealAnimations)) {
		auto data = std::move(j->second);
		_itemRevealAnimations.erase(j);
		if (now) {
			_itemRevealAnimations.emplace(now, std::move(data));
		} else {
			revealItemsCallback();
		}
	}
}

void ListWidget::itemRemoved(not_null<const HistoryItem*> item) {
	_sendingLanding.pending.remove(item);
	_sendingLanding.landed.remove(item);
	if (_reactionsItem.current() == item) {
		_reactionsItem = nullptr;
	}
	if (_selectedTextItem == item) {
		clearTextSelection();
		_delegate->listTextSelectionUpdated();
	}
	const auto selected = _selected.find(item->fullId());
	if (selected != end(_selected)) {
		removeItemSelection(selected);
	}
	if (_overItemExact == item) {
		_overItemExact = nullptr;
	}
	if (_pressItemExact == item) {
		_pressItemExact = nullptr;
	}
	if (_accessibilityFocusedItem == item) {
		_accessibilityFocusedItem = nullptr;
		_accessibilityFocusedIndex = -1;
	}
	if (_accessibilitySelectionAnchor == item) {
		_accessibilitySelectionAnchor = nullptr;
	}
	_accessibilityIdentities.remove(item);
	_animatedStickersPlayed.remove(item);
	if (_itemRevealLift.item == item.get()
		&& Ui::ReleaseItemRevealLift(_itemRevealLift)) {
		revealItemsCallback();
	}
	const auto i = _views.find(item);
	if (i == end(_views)) {
		return;
	}

	if (_thanosController) {
		_thanosController->captureOnRemoval(item);
	}

	saveScrollState();
	const auto saved = Tgw::ListScroll::CaptureSaved(this);
	const auto guard = gsl::finally([&] {
		Tgw::ListScroll::Keep(this, saved);
		restoreScrollState();
	});

	const auto view = i->second.get();
	_items.erase(
		ranges::remove(_items, view, [](auto view) { return view.get(); }),
		end(_items));
	viewReplaced(view, nullptr);
	_views.erase(i);

	if (_reactionsManager) {
		_reactionsManager->remove(item->fullId());
	}
	if (_replyButtonManager) {
		_replyButtonManager->remove(item->fullId());
	}
	updateItemsGeometry();
}

QPoint ListWidget::mapPointToItem(
		QPoint point,
		const Element *view) const {
	if (!view) {
		return QPoint();
	}
	return point
		- QPoint(SelectionViewOffset(this, view), itemTop(view));
}

rpl::producer<FullMsgId> ListWidget::editMessageRequested() const {
	return _requestedToEditMessage.events();
}

void ListWidget::editMessageRequestNotify(FullMsgId item) const {
	_requestedToEditMessage.fire(std::move(item));
}

bool ListWidget::lastMessageEditRequestNotify() const {
	const auto now = base::unixtime::now();
	const auto &list = ranges::views::reverse(_items);
	const auto notSponsored = ranges::find_if(list, [](
			not_null<Element*> view) {
		return !view->data()->isSponsored();
	});
	if (notSponsored != end(list) && (*notSponsored)->data()->isLocal()) {
		const auto last = (*notSponsored)->data();
		if (last->media() && last->media()->allowsEdit()) {
			controller()->show(Box(Ui::EditCaptionBox, *notSponsored));
			return true;
		}
		return false;
	}
	auto proj = [&](not_null<Element*> view) {
		return view->data()->allowsEdit(now)
			&& !view->data()->isUploading();
	};
	const auto it = ranges::find_if(list, std::move(proj));
	if (it == end(list)) {
		return false;
	} else {
		const auto item
			= session().data().groups().findItemToEdit((*it)->data()).get();
		editMessageRequestNotify(item->fullId());
		return true;
	}
}

auto ListWidget::replyToMessageRequested() const
-> rpl::producer<ReplyToMessageRequest> {
	return _requestedToReplyToMessage.events();
}

void ListWidget::replyToMessageRequestNotify(
		FullReplyTo to,
		bool forceAnotherChat) {
	const auto item = session().data().message(to.messageId);
	if (item && IsAnchoredEphemeral(item)) {
		return;
	}
	if (!to.quote.empty() || to.richQuote) {
		clearTextSelection();
	}
	_requestedToReplyToMessage.fire({ std::move(to), forceAnotherChat });
}

rpl::producer<FullMsgId> ListWidget::showMessageRequested() const {
	return _requestedToShowMessage.events();
}

rpl::producer<FullMsgId> ListWidget::explicitNavigations() const {
	return _explicitNavigations.events();
}

void ListWidget::setInsertTextCallback(Fn<void(QString)> callback) {
	_insertTextCallback = std::move(callback);
}

void ListWidget::insertTextAtCursor(const QString &text) {
	if (_insertTextCallback) {
		_insertTextCallback(text);
	}
}

void ListWidget::replyNextMessage(FullMsgId fullId, bool next) {
	const auto reply = [&](Element *view) {
		if (view) {
			const auto newFullId = view->data()->fullId();
			if (!CanReplyToItem(view->data())) {
				return replyNextMessage(newFullId, next);
			}
			replyToMessageRequestNotify({ newFullId });
			_requestedToShowMessage.fire_copy(newFullId);
		} else {
			replyToMessageRequestNotify({});
			_highlighter.clear();
		}
	};
	const auto replyFirst = [&] {
		if (next) {
			reply(nullptr);
		} else if (!_items.empty()) {
			reply(_items.back().get());
		}
	};
	if (!fullId) {
		replyFirst();
		return;
	}

	auto proj = [&](not_null<Element*> view) {
		return view->data()->fullId() == fullId;
	};
	const auto &list = ranges::views::reverse(_items);
	const auto it = ranges::find_if(list, std::move(proj));
	if (it == end(list)) {
		replyFirst();
		return;
	} else {
		const auto nextIt = it + (next ? -1 : 1);
		if (nextIt == end(list)) {
			return;
		} else if (next && (it == begin(list))) {
			reply(nullptr);
		} else {
			reply(nextIt->get());
		}
	}
}

void ListWidget::setEmptyInfoWidget(base::unique_qptr<Ui::RpWidget> &&w) {
	_emptyInfo = std::move(w);
	if (_emptyInfo) {
		_emptyInfo->setVisible(isEmpty());
	}
}

void ListWidget::setAboutView(AboutView *view) {
	if (_aboutView == view) {
		return;
	}
	if (const auto was = _aboutView ? _aboutView->view() : nullptr) {
		viewReplaced(was, nullptr);
	}
	_aboutView = view;
	updateSize();
	update();
}

void ListWidget::overrideChatMode(std::optional<ElementChatMode> mode) {
	_overrideChatMode = mode;
}

ListWidget::~ListWidget() {
	// Stop listening to session events before any member is destroyed:
	// ~TranslateTracker reverts translations still in flight, which fires
	// viewResizeRequest() back into this half-destroyed widget and through
	// the delegate reaches listScrollTo() when its scroll is already gone.
	lifetime().destroy();

	// Destroy child widgets first, because they may invoke leaveEvent-s.
	_emptyInfo = nullptr;
	if (const auto raw = _menu.release()) {
		crl::on_main(raw, [=] {
			delete raw;
		});
	}

	// Views in _views are destroyed after _reactionsManager, but their
	// destructors may invoke repaintItem() (e.g. by clearing the active
	// click handler), which uses _reactionsManager, so null it explicitly.
	_reactionsManager = nullptr;
}

// Accessibility.

auto ListWidget::accessibleElements() const
-> const std::vector<HistoryView::Element*> & {
	// Accessibility asks about each row separately, several times per row,
	// and every answer needs this list, so building it on each call made
	// reading a long history quadratic. Keep it until the rows change.
	if (_accessibleElements) {
		return *_accessibleElements;
	}
	auto &result = _accessibleElements.emplace();
	result.reserve(_items.size());
	for (const auto &view : _items) {
		if (!view->isHidden()) {
			result.push_back(view.get());
		}
	}
	return result;
}

void ListWidget::invalidateAccessibleElements() {
	_accessibleElements = std::nullopt;
	_accessibilityUnreadBar = nullptr;
}

int ListWidget::accessibilityNewestIndex(int count) const {
	return _inverted ? 0 : (count - 1);
}

int ListWidget::accessibilityUnreadBarIndex() const {
	if (!_bar.element || _bar.hidden) {
		return -1;
	}
	const auto &elements = accessibleElements();
	if (_accessibilityUnreadBar != _bar.element) {
		_accessibilityUnreadBar = _bar.element;
		_accessibilityUnreadBarIndex = -1;
		for (auto i = 0, count = int(elements.size()); i != count; ++i) {
			if (elements[i] == _bar.element) {
				_accessibilityUnreadBarIndex = i;
				break;
			}
		}
	}
	return _accessibilityUnreadBarIndex;
}

auto ListWidget::computeActiveColumns(int row) const
-> const std::vector<HistoryView::MessageSubItem> & {
	const auto barIndex = accessibilityUnreadBarIndex();
	if (barIndex >= 0 && row == barIndex) {
		_activeColumns.clear();
		_activeColumnsView = nullptr;
		return _activeColumns;
	}
	const auto &elements = accessibleElements();
	const auto elementIndex = (barIndex >= 0 && row > barIndex)
		? (row - 1)
		: row;
	if (elementIndex < 0 || elementIndex >= int(elements.size())) {
		_activeColumns.clear();
		_activeColumnsView = nullptr;
		return _activeColumns;
	}
	const auto view = elements[elementIndex];
	if (_activeColumnsView == view) {
		return _activeColumns;
	}
	_activeColumnsView = view;
	_activeColumns = HistoryView::ActiveMessageSubItems(
		view,
		view->data()->history());
	return _activeColumns;
}

void ListWidget::setAccessibilityFocusedItem(
		int index,
		HistoryItem *item) {
	if (_accessibilityFocusedIndex == index
		&& _accessibilityFocusedItem == item) {
		return;
	}
	_accessibilityFocusedIndex = index;
	_accessibilityFocusedItem = item;
	announceAccessibilityFocus(index);
}

void ListWidget::announceAccessibilityFocus(int index) {
	if (index < 0) {
		return;
	}
	accessibilityChildNameChanged(index);
	accessibilityChildFocused(index);
}

void ListWidget::toggleMessageSelection() {
	changeAccessibilitySelection(
		_accessibilityFocusedIndex,
		SelectAction::Invert);
}

void ListWidget::changeAccessibilitySelection(
		int index,
		SelectAction action) {
	const auto barIndex = accessibilityUnreadBarIndex();
	if (index < 0 || (barIndex >= 0 && index == barIndex)) {
		return;
	}
	const auto elements = accessibleElements();
	const auto elementIndex = (barIndex >= 0 && index > barIndex)
		? (index - 1)
		: index;
	if (elementIndex < 0 || elementIndex >= int(elements.size())) {
		return;
	}
	const auto view = elements[elementIndex];
	const auto item = view->data();
	// Growing the selection respects the same restrictions the mouse
	// paths check; deselecting an already selected message stays
	// possible even after a restriction became active, matching them.
	const auto selecting = (action == SelectAction::Select)
		|| ((action == SelectAction::Invert)
			&& !isSelectedAsGroup(_selected, item));
	if (selecting && (!_selectEnabled || hasSelectRestriction())) {
		return;
	}
	// Detect the change by container size, not by the group membership
	// flip: deselecting a partially selected album really mutates the
	// selection while isSelectedAsGroup() stays false both before and
	// after. Selection changes here are pure adds or removes, so an
	// unchanged size means nothing changed and no repaint, top bar
	// update or announcement is due.
	const auto sizeBefore = _selected.size();
	changeSelectionAsGroup(_selected, item, action);
	if (_selected.size() == sizeBefore) {
		return;
	}
	clearTextSelection();
	repaintItem(view);
	pushSelectedItems();
	accessibilityChildSelectionChanged(index);
	accessibilityChildNameChanged(index);
}

void ListWidget::extendAccessibilitySelection(
		int oldIndex,
		int newIndex) {
	// Windows-Explorer-style Shift+arrow range selection. The anchor is
	// the row the current range grows from: re-established here whenever
	// it is missing, no longer listed or the selection is empty, so an
	// interrupted or cancelled range simply starts a fresh one at the
	// focused row. Growing away from the anchor selects the row being
	// entered (and the origin row on the first step), stepping back
	// towards it deselects the row being left.
	const auto elements = accessibleElements();
	const auto barIndex = accessibilityUnreadBarIndex();
	const auto itemAt = [&](int index) {
		return AccessibilityItemAtIndex(index, elements, barIndex);
	};
	if (oldIndex < 0) {
		_accessibilitySelectionAnchor = itemAt(newIndex);
		changeAccessibilitySelection(newIndex, SelectAction::Select);
		return;
	}
	auto anchorIndex = -1;
	if (_accessibilitySelectionAnchor && hasSelectedItems()) {
		for (auto i = 0, n = int(elements.size()); i != n; ++i) {
			if (elements[i]->data().get()
				== _accessibilitySelectionAnchor) {
				anchorIndex = (barIndex >= 0 && i >= barIndex)
					? (i + 1)
					: i;
				break;
			}
		}
	}
	if (anchorIndex < 0) {
		_accessibilitySelectionAnchor = itemAt(oldIndex);
		if (!_accessibilitySelectionAnchor) {
			// Re-anchoring on the unread-bar row (it has no item): anchor
			// to the row being entered instead, so the next Shift+arrow
			// can resolve the anchor and shrink the range. Leaving the
			// anchor null here would make every following step re-anchor
			// at its own old index and always read as growing.
			_accessibilitySelectionAnchor = itemAt(newIndex);
		}
		anchorIndex = oldIndex;
	}
	const auto growing = std::abs(newIndex - anchorIndex)
		> std::abs(oldIndex - anchorIndex);
	if (growing) {
		if (oldIndex == anchorIndex) {
			changeAccessibilitySelection(
				oldIndex,
				SelectAction::Select);
		}
		changeAccessibilitySelection(newIndex, SelectAction::Select);
	} else {
		changeAccessibilitySelection(oldIndex, SelectAction::Deselect);
	}
}

void ListWidget::playPauseFocusedMedia() {
	const auto elements = accessibleElements();
	const auto item = AccessibilityItemAtIndex(
		_accessibilityFocusedIndex,
		elements,
		accessibilityUnreadBarIndex());
	if (!item) {
		return;
	}
	if (const auto media = item->media()) {
		if (const auto document = media->document()) {
			if (document->isVoiceMessage()
				|| document->isSong()
				|| document->isAudioFile()
				|| document->isVideoMessage()) {
				// Go the same way as a mouse click on the media, so that
				// the playlist gets the same context (e.g. is not scoped
				// to a single topic when the whole forum is shown).
				_delegate->listOpenDocument(document, item->fullId(), false);
			}
		}
	}
}

int ListWidget::accessibilityChildCount() const {
	const auto barIndex = accessibilityUnreadBarIndex();
	return int(accessibleElements().size()) + (barIndex >= 0 ? 1 : 0);
}

QString ListWidget::accessibilityChildName(int index) const {
	const auto barIndex = accessibilityUnreadBarIndex();
	if (barIndex >= 0 && index == barIndex) {
		return _bar.element
			? HistoryView::UnreadBarAccessibilityName(_bar.element)
			: tr::lng_unread_bar_some(tr::now);
	}
	const auto &elements = accessibleElements();
	const auto elementIndex = (barIndex >= 0 && index > barIndex)
		? (index - 1)
		: index;
	if (elementIndex < 0 || elementIndex >= int(elements.size())) {
		return {};
	}
	const auto view = elements[elementIndex];
	return HistoryView::MessageAccessibilityName(
		view,
		view->data()->history());
}

Ui::AccessibilityState ListWidget::accessibilityState() const {
	// The list allows selecting multiple messages (Ctrl+Space, plain
	// Space while the selection is not empty, Shift+arrows for ranges)
	// and the selection may be emptied again, so the UIA selection
	// pattern must report CanSelectMultiple and must not claim
	// IsSelectionRequired once something got selected.
	return {
		.extSelectable = true,
		.multiSelectable = true,
	};
}

QAccessible::State ListWidget::accessibilityChildState(int index) const {
	QAccessible::State state;
	state.focusable = true;
	const auto barIndex = accessibilityUnreadBarIndex();
	if (barIndex < 0 || index != barIndex) {
		state.selectable = true;
		const auto &elements = accessibleElements();
		const auto elementIndex = (barIndex >= 0 && index > barIndex)
			? (index - 1)
			: index;
		if (elementIndex >= 0
			&& elementIndex < int(elements.size())) {
			const auto item = elements[elementIndex]->data();
			if (_selected.contains(item->fullId())) {
				state.selected = true;
			}
		}
	}
	if (index == _accessibilityFocusedIndex) {
		state.focused = true;
		state.active = true;
	}
	return state;
}

QAccessible::Role ListWidget::accessibilityChildRole() const {
	return QAccessible::Role::ListItem;
}

QAccessible::Role ListWidget::accessibilityChildRoleAt(int index) const {
	// The unread bar divides the read messages from the unread ones, it
	// is not a message itself - a separator to a screen reader, which also
	// keeps it out of the selection and the item count.
	const auto barIndex = accessibilityUnreadBarIndex();
	return (barIndex >= 0 && index == barIndex)
		? QAccessible::Role::Separator
		: accessibilityChildRole();
}

Ui::AccessibilitySetPosition ListWidget::accessibilityChildSetPosition(
		int index) const {
	// The unread bar is not one of the messages: it has no position of its
	// own and does not count, so the messages below it are not shifted.
	const auto count = accessibilityChildCount();
	const auto barIndex = accessibilityUnreadBarIndex();
	if (barIndex < 0) {
		return { index + 1, count };
	} else if (index == barIndex) {
		return {};
	}
	return { (index > barIndex) ? index : (index + 1), count - 1 };
}

QRect ListWidget::accessibilityChildRect(int index) const {
	const auto barIndex = accessibilityUnreadBarIndex();
	if (barIndex >= 0 && index == barIndex) {
		if (_bar.element) {
			const auto top = itemTop(_bar.element);
			if (top >= 0) {
				return QRect(
					0,
					top,
					width(),
					HistoryView::UnreadBar::height());
			}
		}
		return QRect();
	}
	const auto &elements = accessibleElements();
	const auto elementIndex = (barIndex >= 0 && index > barIndex)
		? (index - 1)
		: index;
	if (elementIndex < 0 || elementIndex >= int(elements.size())) {
		return QRect();
	}
	const auto view = elements[elementIndex];
	const auto top = itemTop(view);
	if (top < 0) {
		return QRect();
	}
	// When the unread bar is anchored to a message, that message is
	// exposed at index barIndex + 1 in index-space (the bar itself
	// is at barIndex). In element-space the same message sits at
	// elementIndex == barIndex, so we clip the message rect below
	// the overlay drawn at the top of the element.
	if (barIndex >= 0 && elementIndex == barIndex) {
		const auto barHeight = HistoryView::UnreadBar::height();
		return QRect(
			0,
			top + barHeight,
			width(),
			view->height() - barHeight);
	}
	return QRect(0, top, width(), view->height());
}

int ListWidget::accessibilityChildColumnCount(int row) const {
	return computeActiveColumns(row).size();
}

QAccessible::Role ListWidget::accessibilityChildSubItemRole() const {
	return QAccessible::Cell;
}

auto ListWidget::accessibilitySubItemAt(int row, int column) const
-> std::optional<HistoryView::MessageSubItem> {
	const auto barIndex = accessibilityUnreadBarIndex();
	if (barIndex >= 0 && row == barIndex) {
		return std::nullopt;
	}
	const auto &active = computeActiveColumns(row);
	if (column < 0 || column >= int(active.size())) {
		return std::nullopt;
	}
	return active[column];
}

QString ListWidget::accessibilityChildSubItemDescription(
		int row,
		int column) const {
	const auto item = accessibilitySubItemAt(row, column);
	return item ? HistoryView::MessageSubItemLabel(*item) : QString();
}

QString ListWidget::accessibilityChildSubItemIdentifier(
		int row,
		int column) const {
	const auto item = accessibilitySubItemAt(row, column);
	return item ? HistoryView::MessageSubItemIdentifier(*item) : QString();
}

QString ListWidget::accessibilityChildSubItemName(
		int row,
		int column) const {
	const auto barIndex = accessibilityUnreadBarIndex();
	if (barIndex >= 0 && row == barIndex) {
		return {};
	}
	const auto &active = computeActiveColumns(row);
	if (column < 0 || column >= int(active.size())) {
		return {};
	}
	const auto &elements = accessibleElements();
	const auto elementIndex = (barIndex >= 0 && row > barIndex)
		? (row - 1)
		: row;
	if (elementIndex < 0 || elementIndex >= int(elements.size())) {
		return {};
	}
	const auto view = elements[elementIndex];
	return HistoryView::MessageSubItemValue(
		view,
		view->data()->history(),
		active[column]);
}

void ListWidget::checkAnnounceFirstMessages() {
	if (_announceFirstMessages && hasFocus()) {
		InvokeQueued(this, [=] {
			if (_announceFirstMessages && hasFocus()) {
				announceAccessibilityFocusedChild();
			}
		});
	}
}

void ListWidget::announceAccessibilityFocusedChild() {
	const auto count = accessibilityChildCount();
	if (count <= 0) {
		// One-shot for chats focused before their first messages arrived:
		// while the empty list holds focus, remember that the first
		// received slice (or the first live-added message in a genuinely
		// empty chat) should announce the focused message. Fired (queued)
		// from checkAnnounceFirstMessages and disarmed by any real
		// announcement below or in a later focus-in. Deliberately not
		// gated by the screen-reader-mode detector: it may still be false
		// during startup or for valid clients that are not on its
		// allowlist, while the deferred announcement is a no-op without
		// an accessibility client and never moves ordinary keyboard focus.
		_announceFirstMessages = true;
		return;
	}
	_announceFirstMessages = false;
	if (_accessibilityFocusedItem) {
		const auto elements = accessibleElements();
		const auto barIndex = accessibilityUnreadBarIndex();
		auto found = -1;
		for (auto i = 0, n = int(elements.size()); i < n; ++i) {
			if (elements[i]->data().get()
				== _accessibilityFocusedItem) {
				found = (barIndex >= 0 && i >= barIndex)
					? (i + 1)
					: i;
				break;
			}
		}
		if (found >= 0 && found < count) {
			_accessibilityFocusedIndex = found;
			announceAccessibilityFocus(found);
			return;
		}
		// The cached focused item is no longer in the list (it
		// was removed or fell out of the loaded slice since we
		// last had focus). Invalidate the index together with the
		// item: announcing whatever row occupies the old index
		// would leave later actions bound to a row the user never
		// heard about once the list shifts again. The auto-select
		// branch below establishes a fresh focus instead.
		_accessibilityFocusedItem = nullptr;
		_accessibilityFocusedIndex = -1;
	} else if (_accessibilityFocusedIndex >= 0) {
		// A nonnegative index with no cached item means the unread
		// bar was focused. Follow the bar to wherever it sits now,
		// or fall through to pick a fresh focus target when it is
		// gone: the row that occupies the old index was never
		// announced to the user.
		_accessibilityFocusedIndex = accessibilityUnreadBarIndex();
	}
	if (_accessibilityFocusedIndex >= 0
		&& _accessibilityFocusedIndex < count) {
		announceAccessibilityFocus(_accessibilityFocusedIndex);
		return;
	}
	const auto barIndex = accessibilityUnreadBarIndex();
	const auto index = (barIndex >= 0 && barIndex + 1 < count)
		? (barIndex + 1)
		: accessibilityNewestIndex(count);
	const auto elements = accessibleElements();
	const auto item = AccessibilityItemAtIndex(
		index,
		elements,
		barIndex);
	setAccessibilityFocusedItem(index, item);
}

void ListWidget::focusInEvent(QFocusEvent *e) {
	RpWidget::focusInEvent(e);

	InvokeQueued(this, [=] {
		if (hasFocus()) {
			announceAccessibilityFocusedChild();
		}
	});
}

bool ListWidget::accessibilityChildSupportsActions(int index) const {
	// Every message row can be focused and activated and has a stable
	// identity below. Tying the opt-in to a valid identity keeps the
	// action interface off invalid indices and off the unread bar row,
	// which has no meaningful press action.
	return accessibilityChildIdentity(index) != 0;
}

quintptr ListWidget::accessibilityChildIdentity(int index) const {
	// Child indices shift whenever messages are inserted or removed and
	// the unread bar appears or goes away, so a queued action must not
	// be dispatched by index. A raw HistoryItem pointer is not a safe
	// token either: items are destroyed all the time and a new message
	// can be allocated at the same address, silently rebinding a stale
	// provider to an unrelated row (ABA). So the first request issues
	// the item a token from a monotonic counter; itemRemoved() erases
	// the pointer->token entry, and an item reusing the address gets a
	// fresh token, so stale identities resolve to nothing. The unread
	// bar row deliberately has no identity (and no action interface).
	const auto barIndex = accessibilityUnreadBarIndex();
	if (barIndex >= 0 && index == barIndex) {
		return 0;
	}
	const auto &elements = accessibleElements();
	const auto elementIndex = (barIndex >= 0 && index > barIndex)
		? (index - 1)
		: index;
	if (elementIndex < 0 || elementIndex >= int(elements.size())) {
		return 0;
	}
	const auto item = elements[elementIndex]->data();
	const auto i = _accessibilityIdentities.find(item);
	if (i != _accessibilityIdentities.end()) {
		return i->second;
	}
	const auto token = ++_accessibilityIdentityCounter;
	_accessibilityIdentities.emplace(item, token);
	return token;
}

int ListWidget::accessibilityChildIndexByIdentity(
		quintptr identity) const {
	// One pass over the elements looking each item up in the issued
	// tokens map: only an item that was already handed out a token can
	// match, so rows never seen by the accessibility layer just do not
	// compare equal.
	if (!identity) {
		return -1;
	}
	const auto &elements = accessibleElements();
	const auto barIndex = accessibilityUnreadBarIndex();
	for (auto i = 0, n = int(elements.size()); i != n; ++i) {
		const auto j = _accessibilityIdentities.find(
			elements[i]->data());
		if (j != _accessibilityIdentities.end()
			&& j->second == identity) {
			return (barIndex >= 0 && i >= barIndex) ? (i + 1) : i;
		}
	}
	return -1;
}

void ListWidget::pruneAccessibilityIdentities() {
	// Items usually outlive their views by the whole session, so with
	// the identities erased only in itemRemoved() the map would keep an
	// entry for every row the accessibility layer ever touched while
	// the slice window scrolls by. Once an item loses its view it is
	// no longer exposed as an accessibility child, so drop its token:
	// tokens are never reused, which means an identity the assistive
	// technology still holds simply stops resolving, exactly as if the
	// item was removed. Items with views keep their tokens (reissuing
	// one would invalidate the provider of a live row), and so does the
	// accessibility-focused item, whose identity must survive scrolling
	// away and back.
	for (auto i = begin(_accessibilityIdentities)
		; i != end(_accessibilityIdentities);) {
		const auto item = i->first.get();
		if (item != _accessibilityFocusedItem && !viewForItem(item)) {
			i = _accessibilityIdentities.erase(i);
		} else {
			++i;
		}
	}
}

void ListWidget::applyAccessibilityFocus(
		int index,
		bool announceAlways) {
	const auto elements = accessibleElements();
	const auto barIndex = accessibilityUnreadBarIndex();
	const auto item = AccessibilityItemAtIndex(index, elements, barIndex);
	_explicitNavigations.fire(item ? item->fullId() : FullMsgId());
	const auto changed = (_accessibilityFocusedIndex != index)
		|| (_accessibilityFocusedItem != item);
	_accessibilitySelectionAnchor = nullptr;
	_accessibilityFocusedIndex = index;
	_accessibilityFocusedItem = item;
	// Exactly one announcement: directly when the widget already has
	// focus, via focusInEvent when keyboard focus is being taken.
	if (hasFocus()) {
		if (changed || announceAlways) {
			announceAccessibilityFocus(index);
		}
	} else {
		setFocus();
	}
	const auto rect = accessibilityChildRect(index);
	if (!rect.isEmpty()) {
		if (rect.top() < _visibleTop) {
			_delegate->listScrollTo(rect.top());
		} else if (rect.bottom() > _visibleBottom) {
			_delegate->listScrollTo(rect.bottom()
				- (_visibleBottom - _visibleTop));
		}
	}
	if (markingMessagesRead() && item) {
		_delegate->listMarkReadTill(item);
	}
}

void ListWidget::accessibilityChildSetFocus(quintptr identity) {
	// UIA invokes provider actions (SetFocus) on a background thread, so
	// hop to the main thread before touching any widget state. Resolve
	// the stable identity to its current index here (not on the
	// background thread) so a list mutation does not move focus to
	// another row.
	crl::on_main(this, [=] {
		// An explicit accessibility SetFocus is itself sufficient
		// authorization, so we do not gate it on the screen-reader-mode
		// detector: the UIA provider already reported success to the
		// caller, and the detector may still be false during startup or
		// for valid clients that are not on its allowlist.
		const auto index = accessibilityChildIndexByIdentity(identity);
		if (index < 0) {
			return;
		}
		applyAccessibilityFocus(index, true);
	});
}

void ListWidget::accessibilityChildActivate(quintptr identity) {
	// A mouse click on a message body performs no action, so Invoke
	// mirrors the click and only takes the accessibility focus onto the
	// row. Same background-thread hop and identity resolution as
	// SetFocus above.
	crl::on_main(this, [=] {
		const auto index = accessibilityChildIndexByIdentity(identity);
		if (index < 0) {
			return;
		}
		applyAccessibilityFocus(index, true);
	});
}

void ConfirmDeleteSelectedItems(not_null<ListWidget*> widget) {
	const auto items = widget->getSelectedItems();
	if (items.empty()) {
		return;
	}
	const auto controller = widget->controller();
	const auto owner = &controller->session().data();
	if (ranges::all_of(items, &SelectedItem::ephemeral)) {
		auto ephemeralItems = std::vector<not_null<HistoryItem*>>();
		ephemeralItems.reserve(items.size());
		for (const auto &item : items) {
			if (const auto i = owner->message(item.msgId)) {
				ephemeralItems.push_back(i);
			}
		}
		ConfirmDeleteSelectedEphemeral(
			controller->uiShow(),
			std::move(ephemeralItems),
			crl::guard(widget, [=] { widget->cancelSelection(); }));
		return;
	}
	auto historyItems = std::vector<not_null<HistoryItem*>>();
	historyItems.reserve(items.size());
	for (const auto &item : items) {
		if (!item.canDelete) {
			return;
		} else if (const auto i = owner->message(item.msgId)) {
			historyItems.push_back(i);
		}
	}
	const auto confirmed = crl::guard(widget, [=] {
		widget->cancelSelection();
	});
	const auto mixed = ranges::any_of(items, &SelectedItem::ephemeral);
	if (!mixed && CanCreateModerateMessagesBox(historyItems)) {
		const auto opt = DefaultModerateMessagesBoxOptions();
		controller->show(Box(
			CreateModerateMessagesBox,
			ModerateMessagesBoxEntry{ .items = historyItems },
			confirmed,
			opt));
	} else {
		auto box = Box<DeleteMessagesBox>(
			&widget->session(),
			widget->getSelectedIds());
		box->setDeleteConfirmedCallback(confirmed);
		controller->show(std::move(box));
	}
}

void ConfirmForwardSelectedItems(not_null<ListWidget*> widget) {
	const auto items = widget->getSelectedItems();
	if (items.empty()) {
		return;
	}
	for (const auto &item : items) {
		if (!item.canForward) {
			return;
		}
	}
	auto ids = widget->getSelectedIds();
	const auto weak = base::make_weak(widget);
	Window::ShowForwardMessagesBox(widget->controller(), std::move(ids), [=] {
		if (const auto strong = weak.get()) {
			strong->cancelSelection();
		}
	});
}

void ConfirmSendNowSelectedItems(not_null<ListWidget*> widget) {
	const auto items = widget->getSelectedItems();
	if (items.empty()) {
		return;
	}
	const auto navigation = widget->controller();
	const auto history = [&]() -> History* {
		auto result = (History*)nullptr;
		const auto &data = navigation->session().data();
		for (const auto &item : items) {
			if (!item.canSendNow) {
				return nullptr;
			}
			const auto message = data.message(item.msgId);
			if (message) {
				result = message->history();
			}
		}
		return result;
	}();
	if (!history) {
		return;
	}
	const auto clearSelection = [weak = base::make_weak(widget)] {
		if (const auto strong = weak.get()) {
			strong->cancelSelection();
		}
	};
	Window::ShowSendNowMessagesBox(
		navigation,
		history,
		widget->getSelectedIds(),
		clearSelection);
}

CopyRestrictionType CopyRestrictionTypeFor(
		not_null<PeerData*> peer,
		HistoryItem *item) {
	return (peer->allowsForwarding() && (!item || !item->forbidsForward()))
		? CopyRestrictionType::None
		: peer->isUser()
		? CopyRestrictionType::User
		: peer->isBroadcast()
		? CopyRestrictionType::Channel
		: CopyRestrictionType::Group;
}

CopyRestrictionType CopyMediaRestrictionTypeFor(
		not_null<PeerData*> peer,
		not_null<HistoryItem*> item) {
	if (const auto all = CopyRestrictionTypeFor(peer, item)
		; all != CopyRestrictionType::None) {
		return all;
	}
	return !item->forbidsSaving()
		? CopyRestrictionType::None
		: peer->isUser()
		? CopyRestrictionType::User
		: peer->isBroadcast()
		? CopyRestrictionType::Channel
		: CopyRestrictionType::Group;
}

CopyRestrictionType SelectRestrictionTypeFor(
		not_null<PeerData*> peer) {
	if (const auto chat = peer->asChat()) {
		return chat->canDeleteMessages()
			? CopyRestrictionType::None
			: CopyRestrictionTypeFor(peer);
	} else if (const auto channel = peer->asChannel()) {
		return channel->canDeleteMessages()
			? CopyRestrictionType::None
			: CopyRestrictionTypeFor(peer);
	}
	return CopyRestrictionTypeFor(peer);
}

PeerData *FirstRevealWaitPeer(not_null<HistoryItem*> item) {
	if (item->out()) {
		return nullptr;
	}
	auto peer = item->history()->peer.get();
	while (const auto to = peer->migrateTo()) {
		peer = to;
	}
	if (peer->barSettings()) {
		return nullptr;
	} else if (HasWithheldInlineKeyboard(item)) {
		return peer;
	}
	const auto &groups = item->history()->owner().groups();
	if (const auto group = groups.find(item)) {
		for (const auto &member : group->items) {
			if (HasWithheldInlineKeyboard(member)) {
				return peer;
			}
		}
	}
	return nullptr;
}

} // namespace HistoryView
