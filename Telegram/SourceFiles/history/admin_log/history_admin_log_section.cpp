/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/admin_log/history_admin_log_section.h"

#include "apiwrap.h"
#include "base/timer.h"
#include "core/shortcuts.h"
#include "data/data_channel.h"
#include "data/data_session.h"
#include "dialogs/dialogs_key.h"
#include "history/admin_log/history_admin_log_filter.h"
#include "history/admin_log/history_admin_log_inner.h"
#include "info/profile/info_profile_values.h"
#include "lang/lang_keys.h"
#include "profile/profile_back_button.h"
#include "ui/boxes/confirm_box.h"
#include "ui/chat/chat_style.h"
#include "ui/controls/jump_down_button.h"
#include "ui/controls/swipe_handler.h"
#include "ui/controls/userpic.h"
#include "ui/effects/animations.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/elastic_scroll.h"
#include "ui/widgets/shadow.h"
#include "ui/ui_utility.h"
#include "ui/unread_badge.h"
#include "ui/unread_counter_format.h"
#include "window/window_adaptive.h"
#include "window/window_session_controller.h"

#include "styles/style_chat.h"
#include "styles/style_chat_helpers.h"
#include "styles/style_info.h"
#include "styles/style_window.h"

namespace AdminLog {

class FixedBar final : public Ui::RpWidget {
public:
	FixedBar(
		QWidget *parent,
		not_null<Window::SessionController*> controller,
		not_null<ChannelData*> channel);

	[[nodiscard]] rpl::producer<> searchCancelRequests() const;
	[[nodiscard]] rpl::producer<QString> searchRequests() const;

	// When animating mode is enabled the content is hidden and the
	// whole fixed bar acts like a back button.
	void setAnimatingMode(bool enabled);

	void applyFilter(const FilterValue &value);
	void goBack();
	void showSearch();
	bool setSearchFocus() {
		if (_searchShown) {
			_field->setFocus();
			return true;
		}
		return false;
	}

protected:
	void mousePressEvent(QMouseEvent *e) override;
	void paintEvent(QPaintEvent *e) override;
	int resizeGetHeight(int newWidth) override;

private:
	void toggleSearch();
	void cancelSearch();
	void searchUpdated();
	void applySearch();
	void searchAnimationCallback();

	not_null<Window::SessionController*> _controller;
	not_null<ChannelData*> _channel;
	object_ptr<Ui::InputField> _field;
	object_ptr<Profile::BackButton> _backButton;
	object_ptr<Ui::IconButton> _search;
	object_ptr<Ui::CrossButton> _cancel;

	Ui::Animations::Simple _searchShownAnimation;
	bool _searchShown = false;
	bool _animatingMode = false;
	base::Timer _searchTimer;

	rpl::event_stream<> _searchCancelRequests;
	rpl::event_stream<QString> _searchRequests;

};

object_ptr<Window::SectionWidget> SectionMemento::createWidget(
		QWidget *parent,
		not_null<Window::SessionController*> controller,
		Window::Column column,
		const QRect &geometry) {
	if (column == Window::Column::Third) {
		return nullptr;
	}
	auto result = object_ptr<Widget>(parent, controller, _channel);
	result->setInternalState(geometry, this);
	return result;
}

FixedBar::FixedBar(
	QWidget *parent,
	not_null<Window::SessionController*> controller,
	not_null<ChannelData*> channel)
: RpWidget(parent)
, _controller(controller)
, _channel(channel)
, _field(this, st::defaultMultiSelectSearchField, tr::lng_dlg_filter())
, _backButton(this)
, _search(this, st::topBarSearch)
, _cancel(this, st::historyAdminLogCancelSearch) {
	_backButton->moveToLeft(0, 0);
	_backButton->setClickedCallback([=] { goBack(); });
	_search->setClickedCallback([=] { showSearch(); });
	_cancel->setClickedCallback([=] { cancelSearch(); });
	_field->hide();
	_field->cancelled() | rpl::on_next([=] {
		cancelSearch();
	}, _field->lifetime());
	_field->changes() | rpl::on_next([=] {
		searchUpdated();
	}, _field->lifetime());
	_field->submits(
	) | rpl::on_next([=] { applySearch(); }, _field->lifetime());
	_searchTimer.setCallback([=] { applySearch(); });

	_cancel->hide(anim::type::instant);

	_backButton->setSubtext(tr::lng_admin_log_title_all(tr::now));
	Info::Profile::NameValue(channel) | rpl::on_next([=](QString name) {
		_backButton->setText(name);
	}, _backButton->lifetime());
	const auto photo = Ui::CreateChild<Ui::Userpic>(
		_backButton.get(),
		channel,
		st::topBarInfoButton);
	_backButton->setWidget(photo);

	const auto badge = Ui::CreateChild<Ui::UnreadBadge>(_backButton.get());
	badge->setAttribute(Qt::WA_TransparentForMouseEvents);
	rpl::combine(
		controller->adaptive().oneColumnValue(),
		_backButton->widthValue()
	) | rpl::on_next([=](bool oneColumn, int width) {
		badge->setVisible(oneColumn && width >= st::historyTopBarBack.width);
	}, badge->lifetime());

	const auto history = channel->owner().history(channel);
	rpl::single(rpl::empty_value()) | rpl::then(
		channel->owner().unreadBadgeChanges()
	) | rpl::on_next([=] {
		const auto &owner = channel->owner();
		const auto counter = owner.unreadBadgeIgnoreOne(history);
		const auto muted = owner.unreadBadgeMutedIgnoreOne(history);
		const auto text = counter
			? FormatUnreadCounterShort(counter)
			: QString();
		badge->setText(text, !muted);
		badge->move(
			st::historyTopBarBack.width - badge->width(),
			st::titleUnreadCounterTop);
	}, badge->lifetime());
}

void FixedBar::applyFilter(const FilterValue &value) {
	auto hasFilter = value.flags || value.admins;
	_backButton->setText(hasFilter
		? tr::lng_admin_log_title_selected(tr::now)
		: tr::lng_admin_log_title_all(tr::now));
}

void FixedBar::goBack() {
	_controller->showBackFromStack();
}

void FixedBar::showSearch() {
	if (!_searchShown) {
		toggleSearch();
	}
}

void FixedBar::toggleSearch() {
	_searchShown = !_searchShown;
	_cancel->toggle(_searchShown, anim::type::normal);
	_searchShownAnimation.start(
		[=] { searchAnimationCallback(); },
		_searchShown ? 0. : 1.,
		_searchShown ? 1. : 0.,
		st::historyAdminLogSearchSlideDuration);
	_search->setDisabled(_searchShown);
	if (_searchShown) {
		_field->show();
		_field->setFocus();
	} else {
		_searchCancelRequests.fire({});
	}
}

void FixedBar::searchAnimationCallback() {
	if (!_searchShownAnimation.animating()) {
		_field->setVisible(_searchShown);
		_search->setIconOverride(
			_searchShown ? &st::topBarSearch.icon : nullptr,
			_searchShown ? &st::topBarSearch.icon : nullptr);
		_search->setRippleColorOverride(
			_searchShown ? &st::topBarBg : nullptr);
		_search->setCursor(
			_searchShown ? style::cur_default : style::cur_pointer);
		_backButton->setOpacity(1.);
	}
	resizeToWidth(width());
}

void FixedBar::cancelSearch() {
	if (_searchShown) {
		if (!_field->getLastText().isEmpty()) {
			_field->clear();
			_field->setFocus();
			applySearch();
		} else {
			toggleSearch();
		}
	}
}

void FixedBar::searchUpdated() {
	if (_field->getLastText().isEmpty()) {
		applySearch();
	} else {
		_searchTimer.callOnce(AutoSearchTimeout);
	}
}

void FixedBar::applySearch() {
	_searchRequests.fire_copy(_field->getLastText());
}

int FixedBar::resizeGetHeight(int newWidth) {
	const auto offset = st::historySendRight + st::lineWidth;
	const auto searchShownLeft = st::topBarArrowPadding.left();
	const auto searchHiddenLeft = newWidth - _search->width() - offset;
	const auto searchShown = _searchShownAnimation.value(_searchShown
		? 1.
		: 0.);
	const auto searchCurrentLeft = anim::interpolate(
		searchHiddenLeft,
		searchShownLeft,
		searchShown);
	_search->moveToLeft(searchCurrentLeft, 0);
	_backButton->setOpacity(1. - searchShown);
	_backButton->resizeToWidth(searchCurrentLeft);
	_backButton->moveToLeft(0, 0);

	const auto cancelLeft = newWidth - _cancel->width() - offset;
	_cancel->moveToLeft(cancelLeft, 0);

	const auto newHeight = _backButton->height();
	const auto fieldLeft = searchShownLeft + _search->width();
	_field->setGeometryToLeft(
		fieldLeft,
		st::historyAdminLogSearchTop,
		cancelLeft - fieldLeft,
		_field->height());

	return newHeight;
}

rpl::producer<> FixedBar::searchCancelRequests() const {
	return _searchCancelRequests.events();
}

rpl::producer<QString> FixedBar::searchRequests() const {
	return _searchRequests.events();
}

void FixedBar::setAnimatingMode(bool enabled) {
	if (_animatingMode != enabled) {
		_animatingMode = enabled;
		setCursor(_animatingMode ? style::cur_pointer : style::cur_default);
		if (_animatingMode) {
			setAttribute(Qt::WA_OpaquePaintEvent, false);
			hideChildren();
		} else {
			setAttribute(Qt::WA_OpaquePaintEvent);
			showChildren();
			_field->hide();
			_cancel->setVisible(false);
		}
		show();
	}
}

void FixedBar::paintEvent(QPaintEvent *e) {
	if (!_animatingMode) {
		auto p = QPainter(this);
		p.fillRect(e->rect(), st::topBarBg);
	}
}

void FixedBar::mousePressEvent(QMouseEvent *e) {
	if (e->button() == Qt::LeftButton) {
		goBack();
	} else {
		RpWidget::mousePressEvent(e);
	}
}

Widget::Widget(
	QWidget *parent,
	not_null<Window::SessionController*> controller,
	not_null<ChannelData*> channel)
: Window::SectionWidget(parent, controller, rpl::single<PeerData*>(channel))
, _scroll(this, st::historyScroll)
, _fixedBar(this, controller, channel)
, _fixedBarShadow(this)
, _settingsFilter(
	this,
	tr::lng_menu_settings(tr::now),
	st::historyComposeButton)
, _whatIsThis(this, st::historyAdminLogWhatIsThis)
, _scrollDown(_scroll, st::historyToDown) {
	_fixedBar->move(0, 0);
	_fixedBar->resizeToWidth(width());
	_fixedBar->searchCancelRequests(
	) | rpl::on_next([=] {
		setInnerFocus();
	}, lifetime());
	_fixedBar->searchRequests(
	) | rpl::on_next([=](const QString &query) {
		_inner->applySearch(query);
	}, lifetime());
	_fixedBar->show();

	_whatIsThis->raise();
	_fixedBarShadow->raise();

	controller->adaptive().value(
	) | rpl::on_next([=] {
		updateAdaptiveLayout();
	}, lifetime());

	_scroll->setHandleTouch(false);
	_scroll->lockWheelDirection();
	_inner = _scroll->setOwnedWidget(
		object_ptr<InnerWidget>(this, controller, channel));
	Tgw::ListScroll::WatchInput(_scroll.data(), [=] {
		if (_inner) {
			Tgw::ListScroll::Input(_inner.data());
		}
	});
	_inner->lower();
	_inner->showSearchSignal(
	) | rpl::on_next([=] {
		_fixedBar->showSearch();
	}, lifetime());
	_inner->cancelSignal(
	) | rpl::on_next([=] {
		_fixedBar->goBack();
	}, lifetime());
	_inner->scrollToSignal(
	) | rpl::on_next([=](int top) {
		_scroll->scrollToY(top);
	}, lifetime());
	_inner->newEventsCountValue(
	) | rpl::on_next([=](int count) {
		_scrollDown->setUnreadCount(count);
		updateScrollDownVisibility();
	}, lifetime());

	_scroll->move(0, _fixedBar->height());
	_scroll->show();
	_scroll->setOverscrollBg(QColor(0, 0, 0, 0));
	_scroll->setOverscrollEdges([=] {
		return !_inner || _inner->loadedAtTop();
	}, [=] {
		return !_inner || _inner->loadedAtBottom();
	});
	_scroll->scrolls() | rpl::on_next([=] {
		onScroll();
	}, lifetime());

	_settingsFilter->setClickedCallback([=] {
		showFilter();
	});
	_whatIsThis->setClickedCallback([=] {
		controller->show(Ui::MakeInformBox(channel->isMegagroup()
			? tr::lng_admin_log_about_text()
			: tr::lng_admin_log_about_text_channel()));
	});

	setupShortcuts();
	setupSwipeReply();
	setupScrollDownButton();
}

void Widget::setupScrollDownButton() {
	_scrollDown->setClickedCallback([=] { scrollDownClicked(); });
	updateScrollDownVisibility();
}

void Widget::scrollDownClicked() {
	_inner->resetNewEventsCount();
	const auto scrollTo = _scroll->scrollTopMax();
	auto scrollTop = _scroll->scrollTop();
	if (scrollTop == scrollTo) {
		_scrollToAnimation.stop();
		return;
	}
	const auto consumed = [=] {
		return _inner ? Tgw::ListScroll::Consumed(_inner.data()) : uint32();
	};
	const auto count = consumed();
	const auto maxAnimatedDelta = _scroll->height();
	auto transition = anim::sineInOut;
	if (scrollTo > scrollTop + maxAnimatedDelta) {
		scrollTop = scrollTo - maxAnimatedDelta;
		_scroll->scrollToY(scrollTop);
		transition = anim::easeOutCubic;
	}
	_scrollToAnimation.stop();
	Tgw::ListScroll::Input(_inner.data());
	_scrollToFlight.start(
		scrollTop,
		scrollTo,
		consumed,
		count,
		[=] {
			return _inner ? Tgw::ListScroll::Inputs(_inner.data()) : uint32();
		},
		[=] { return std::make_optional(_scroll->scrollTopMax()); });
	_scrollToFlight.animate(
		&_scrollToAnimation,
		[=] { scrollToAnimationCallback(); },
		scrollTop,
		scrollTo,
		st::slideDuration,
		transition);
}

void Widget::scrollToAnimationCallback() {
	const auto scrollTo = _scroll->scrollTopMax();
	const auto value = _scrollToAnimation.value(scrollTo);
	_scrollToFlight.frame(
		0,
		value,
		_scroll->scrollTop(),
		!_scrollToAnimation.animating(),
		[=](int top) { _scroll->scrollToY(top); });
}

void Widget::updateScrollDownVisibility() {
	if (_scroll->isHidden()) {
		return;
	}
	const auto top = _scroll->scrollTop() + st::historyToDownShownAfter / 4;
	const auto hasPendingEvents = _scrollDown->unreadCount() > 0;
	startScrollDownButtonAnimation(hasPendingEvents
		|| top < _scroll->scrollTopMax());
}

void Widget::startScrollDownButtonAnimation(bool shown) {
	if (_scrollDownIsShown == shown) {
		return;
	}
	_scrollDownIsShown = shown;
	_scrollDownShown.start(
		[=] { updateScrollDownPosition(); },
		_scrollDownIsShown ? 0. : 1.,
		_scrollDownIsShown ? 1. : 0.,
		st::historyToDownDuration);
}

void Widget::updateScrollDownPosition() {
	// _scrollDown is a child widget of _scroll, not me.
	const auto top = anim::interpolate(
		0,
		_scrollDown->height() + st::historyToDownPosition.y(),
		_scrollDownShown.value(_scrollDownIsShown ? 1. : 0.));
	_scrollDown->moveToRight(
		st::historyToDownPosition.x(),
		_scroll->height() - top);
	const auto shouldBeHidden
		= !_scrollDownIsShown && !_scrollDownShown.animating();
	if (shouldBeHidden != _scrollDown->isHidden()) {
		_scrollDown->setVisible(!shouldBeHidden);
	}
}

void Widget::showFilter() {
	_inner->showFilter([this](FilterValue &&filter) {
		applyFilter(std::move(filter));
		controller()->hideLayer();
	});
}

void Widget::updateAdaptiveLayout() {
	_fixedBarShadow->moveToLeft(
		controller()->adaptive().isOneColumn()
			? 0
			: st::lineWidth,
		_fixedBar->height());
}

not_null<ChannelData*> Widget::channel() const {
	return _inner->channel();
}

Dialogs::RowDescriptor Widget::activeChat() const {
	return {
		channel()->owner().history(channel()),
		FullMsgId(channel()->id, ShowAtUnreadMsgId)
	};
}

QPixmap Widget::grabForShowAnimation(
		const Window::SectionSlideParams &params) {
	if (params.withTopBarShadow) {
		_fixedBarShadow->hide();
	}
	auto result = Ui::GrabWidget(this);
	if (params.withTopBarShadow) {
		_fixedBarShadow->show();
	}
	return result;
}

void Widget::doSetInnerFocus() {
	if (!_fixedBar->setSearchFocus()) {
		_inner->setFocus();
	}
}

bool Widget::showInternal(
		not_null<Window::SectionMemento*> memento,
		const Window::SectionShow &params) {
	if (auto logMemento = dynamic_cast<SectionMemento*>(memento.get())) {
		if (logMemento->getChannel() == channel()) {
			restoreState(logMemento);
			return true;
		}
	}
	return false;
}

void Widget::setInternalState(
		const QRect &geometry,
		not_null<SectionMemento*> memento) {
	setGeometry(geometry);
	Ui::SendPendingMoveResizeEvents(this);
	restoreState(memento);
}

void Widget::setupShortcuts() {
	Shortcuts::Requests(
	) | rpl::filter([=] {
		return Ui::AppInFocus()
			&& Ui::InFocusChain(this)
			&& !controller()->isLayerShown()
			&& isActiveWindow();
	}) | rpl::on_next([=](not_null<Shortcuts::Request*> request) {
		using Command = Shortcuts::Command;
		request->check(Command::Search, 2) && request->handle([=] {
			_fixedBar->showSearch();
			return true;
		});
	}, lifetime());
}

void Widget::setupSwipeReply() {
	auto update = [=](Ui::Controls::SwipeContextData data) {
		if (data.translation > 0) {
			if (!_swipeBackData.callback) {
				_swipeBackData = Ui::Controls::SetupSwipeBack(
					this,
					[=]() -> std::pair<QColor, QColor> {
						auto context = _inner->preparePaintContext({});
						return {
							context.st->msgServiceBg()->c,
							context.st->msgServiceFg()->c,
						};
					});
			}
			_swipeBackData.callback(data);
			return;
		} else if (_swipeBackData.lifetime) {
			_swipeBackData = {};
		}
	};

	auto init = [=](Ui::Controls::SwipeHandlerInitData data) {
		if (data.direction == Qt::RightToLeft) {
			return Ui::Controls::DefaultSwipeBackHandlerFinishData([=] {
				controller()->showBackFromStack();
			});
		}
		return Ui::Controls::SwipeHandlerFinishData();
	};

	Ui::Controls::SetupSwipeHandler({
		.widget = _inner.data(),
		.scroll = _scroll.data(),
		.update = std::move(update),
		.init = std::move(init),
		.handoff = _inner->touchSwipeHandoff(),
	});
}

std::shared_ptr<Window::SectionMemento> Widget::createMemento() {
	auto result = std::make_shared<SectionMemento>(channel());
	saveState(result.get());
	return result;
}

auto Widget::createIdentityMemento()
-> std::shared_ptr<Window::SectionMemento> {
	return std::make_shared<SectionMemento>(channel());
}

void Widget::saveState(not_null<SectionMemento*> memento) {
	memento->setScrollTop(_scroll->scrollTop());
	_inner->saveState(memento);
}

void Widget::restoreState(not_null<SectionMemento*> memento) {
	_inner->restoreState(memento);
	auto scrollTop = memento->getScrollTop();
	_scroll->scrollToY(scrollTop);
	_inner->setVisibleTopBottom(scrollTop, scrollTop + _scroll->height());
}

void Widget::resizeEvent(QResizeEvent *e) {
	if (!width() || !height()) {
		return;
	}

	const auto contentWidth = width();

	const auto delta = takeTopDelta();
	const auto newScrollTop = _scroll->scrollTop() + delta;
	_fixedBar->resizeToWidth(contentWidth);
	_fixedBarShadow->resize(contentWidth, st::lineWidth);

	const auto bottom = height();
	const auto scrollHeight = bottom
		- _fixedBar->height()
		- _settingsFilter->height();
	const auto scrollSize = QSize(contentWidth, scrollHeight);
	if (_scroll->size() != scrollSize) {
		_scroll->resize(scrollSize);
		_inner->resizeToWidth(scrollSize.width(), _scroll->height());
		_inner->restoreScrollPosition();
	}

	if (!_scroll->isHidden()) {
		if (delta) {
			_scroll->scrollToY(newScrollTop);
		}
		auto scrollTop = _scroll->scrollTop();
		_inner->setVisibleTopBottom(scrollTop, scrollTop + _scroll->height());
	}
	const auto fullWidthButtonRect = myrtlrect(
		0,
		bottom - _settingsFilter->height(),
		contentWidth,
		_settingsFilter->height());
	_settingsFilter->setGeometry(fullWidthButtonRect);
	_whatIsThis->moveToRight(
		st::historySendRight,
		bottom - _whatIsThis->height());

	updateScrollDownPosition();
}

void Widget::paintEvent(QPaintEvent *e) {
	if (animatingShow()) {
		SectionWidget::paintEvent(e);
		return;
	} else if (controller()->contentOverlapped(this, e)) {
		return;
	}
	//if (hasPendingResizedItems()) {
	//	updateListSize();
	//}

	//auto ms = crl::now();
	//_historyDownShown.step(ms);

	const auto clip = e->rect();
	SectionWidget::PaintBackground(controller(), _inner->theme(), this, clip);
}

void Widget::onScroll() {
	int scrollTop = _scroll->scrollTop();
	_inner->setVisibleTopBottom(scrollTop, scrollTop + _scroll->height());
	updateScrollDownVisibility();
}

void Widget::showAnimatedHook(
		const Window::SectionSlideParams &params) {
	_fixedBar->setAnimatingMode(true);
	if (params.withTopBarShadow) {
		_fixedBarShadow->show();
	}
}

void Widget::showFinishedHook() {
	_fixedBar->setAnimatingMode(false);
}

bool Widget::floatPlayerHandleWheelEvent(QEvent *e) {
	return _scroll->viewportEvent(e);
}

QRect Widget::floatPlayerAvailableRect() {
	return mapToGlobal(_scroll->geometry());
}

void Widget::applyFilter(FilterValue &&value) {
	_fixedBar->applyFilter(value);
	_inner->applyFilter(std::move(value));
}

} // namespace AdminLog

