/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "dialogs/dialogs_news_section.h"

#include "api/api_news_feed.h"
#include "core/application.h"
#include "core/core_screenshot_protection.h"
#include "dialogs/dialogs_news_list.h"
#include "info/profile/tabs/info_profile_tabs_strip.h"
#include "lang/lang_keys.h"
#include "mainwidget.h"
#include "mainwindow.h"
#include "ui/effects/animations.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/elastic_scroll.h"
#include "ui/widgets/sliding_tabs.h"
#include "ui/wrap/vertical_layout.h"
#include "ui/painter.h"
#include "ui/ui_utility.h"
#include "window/window_session_controller.h"

#include "styles/style_chat.h"
#include "styles/style_dialogs.h"
#include "styles/style_info.h"

namespace Dialogs {

class NewsSection::TopBar final : public Ui::RpWidget {
public:
	explicit TopBar(QWidget *parent);

	[[nodiscard]] rpl::producer<> backRequests() const;
	[[nodiscard]] rpl::producer<> searchCancelRequests() const;
	[[nodiscard]] bool searchMode() const;
	void toggleSearch(bool shown);
	bool searchSetFocus();

protected:
	int resizeGetHeight(int newWidth) override;
	void resizeEvent(QResizeEvent *e) override;
	void paintEvent(QPaintEvent *e) override;

private:
	[[nodiscard]] int titleLeft() const;
	[[nodiscard]] int searchTop() const;
	void updateControlsGeometry();

	object_ptr<Ui::IconButton> _back;
	object_ptr<Ui::IconButton> _search;
	object_ptr<Ui::InputField> _searchField = { nullptr };
	object_ptr<Ui::CrossButton> _searchCancel = { nullptr };
	Ui::Animations::Simple _searchShown;
	rpl::event_stream<> _backRequests;
	rpl::event_stream<> _searchCancelRequests;
	QString _title;
	bool _searchMode = false;

};

NewsSection::TopBar::TopBar(QWidget *parent)
: RpWidget(parent)
, _back(this, st::historyTopBarBack)
, _search(this, st::topBarSearch) {
	setAttribute(Qt::WA_OpaquePaintEvent);

	_back->setClickedCallback([=] {
		InvokeQueued(_back.data(), [=] {
			_backRequests.fire({});
		});
	});
	_back->setAccessibleName(tr::lng_go_back(tr::now));
	_search->setClickedCallback([=] {
		toggleSearch(true);
	});
	_search->setAccessibleName(tr::lng_shortcuts_search(tr::now));

	tr::lng_news_title(
	) | rpl::on_next([=](const QString &title) {
		_title = title;
		update();
	}, lifetime());
}

rpl::producer<> NewsSection::TopBar::backRequests() const {
	return _backRequests.events();
}

rpl::producer<> NewsSection::TopBar::searchCancelRequests() const {
	return _searchCancelRequests.events();
}

bool NewsSection::TopBar::searchMode() const {
	return _searchMode;
}

void NewsSection::TopBar::toggleSearch(bool shown) {
	if (_searchMode == shown) {
		return;
	}
	_searchMode = shown;
	if (shown && !_searchField) {
		_searchField.create(this, st::dialogsFilter, tr::lng_dlg_filter());
		_searchField->setFocusPolicy(Qt::StrongFocus);
		_searchField->customUpDown(true);
		_searchField->show();
		_searchCancel.create(this, st::dialogsCancelSearch);
		_searchCancel->setAccessibleName(tr::lng_sr_cancel_search(tr::now));
		_searchCancel->show(anim::type::instant);
		_searchCancel->setClickedCallback([=] {
			_searchCancelRequests.fire({});
		});
	}
	const auto callback = [=] {
		updateControlsGeometry();
		update();
	};
	_searchShown.start(
		callback,
		shown ? 0. : 1.,
		shown ? 1. : 0.,
		st::slideWrapDuration,
		anim::easeOutCirc);
	updateControlsGeometry();
	if (shown) {
		_searchField->setFocusFast();
	}
}

bool NewsSection::TopBar::searchSetFocus() {
	if (!_searchMode) {
		return false;
	}
	_searchField->setFocus();
	return true;
}

int NewsSection::TopBar::resizeGetHeight(int newWidth) {
	return st::topBarHeight;
}

void NewsSection::TopBar::resizeEvent(QResizeEvent *e) {
	updateControlsGeometry();
}

void NewsSection::TopBar::paintEvent(QPaintEvent *e) {
	auto p = Painter(this);
	p.fillRect(e->rect(), st::topBarBg);

	const auto shift = searchTop() + height();
	if (shift >= height()) {
		return;
	}
	const auto left = titleLeft();
	const auto rightTaken = st::topBarMenuToggle.width + st::topBarCallSkip;
	const auto available = std::max(
		width() - left - rightTaken - st::topBarNameRightPadding,
		0);
	const auto &font = st::historySavedFont;
	const auto text = (font->width(_title) > available)
		? font->elided(_title, available)
		: _title;
	p.setPen(st::dialogsNameFg);
	p.setFont(font);
	p.drawTextLeft(
		left,
		shift + (height() - font->height) / 2,
		width(),
		text);
}

int NewsSection::TopBar::titleLeft() const {
	return _back->width() + st::normalFont->spacew;
}

int NewsSection::TopBar::searchTop() const {
	const auto shown = _searchShown.value(_searchMode ? 1. : 0.);
	return int((shown - 1.) * height());
}

void NewsSection::TopBar::updateControlsGeometry() {
	if (!_searchMode && !_searchShown.animating() && _searchField) {
		_searchField.destroy();
		_searchCancel.destroy();
	}
	const auto top = searchTop();
	_back->moveToLeft(0, 0);
	_search->moveToRight(
		st::topBarMenuToggle.width - _search->width(),
		top + height());
	if (!_searchField) {
		return;
	}
	const auto left = titleLeft();
	const auto right = st::dialogsFilterSkip + st::dialogsFilterPadding.x();
	const auto fieldWidth = std::max(width() - left - right, 0);
	const auto fieldHeight = _searchField->height();
	_searchField->setGeometryToLeft(
		left,
		top + (height() - fieldHeight) / 2,
		fieldWidth,
		fieldHeight);
	_searchCancel->moveToLeft(
		left + fieldWidth - _searchCancel->width(),
		_searchField->y());
}

object_ptr<Window::SectionWidget> NewsMemento::createWidget(
		QWidget *parent,
		not_null<Window::SessionController*> controller,
		Window::Column column,
		const QRect &geometry) {
	auto result = object_ptr<NewsSection>(parent, controller);
	result->setGeometry(geometry);
	return result;
}

NewsSection::NewsSection(
	QWidget *parent,
	not_null<Window::SessionController*> controller)
: SectionWidget(parent, controller)
, _topBar(this)
, _strip(
	this,
	st::infoProfileTabsStrip,
	Info::Profile::TabsStrip::WidthMode::Equal)
, _body(this, kTabsCount, st::dialogsBg) {
	setAttribute(Qt::WA_OpaquePaintEvent);

	_topBar->backRequests(
	) | rpl::on_next([=] {
		requestClose();
	}, lifetime());

	_topBar->searchCancelRequests(
	) | rpl::on_next([=] {
		closeSearch();
	}, lifetime());

	setupList(0, Api::NewsFeedType::ForYou);
	setupList(1, Api::NewsFeedType::Added);

	rpl::combine(
		tr::lng_news_for_you(tr::marked),
		tr::lng_news_added(tr::marked)
	) | rpl::on_next([=](
			const TextWithEntities &forYou,
			const TextWithEntities &added) {
		_strip->setTabs({
			{ .id = u"0"_q, .text = forYou },
			{ .id = u"1"_q, .text = added },
		});
		_strip->setActiveTab(QString::number(_active));
	}, _strip->lifetime());

	_strip->activated(
	) | rpl::on_next([=](const QString &id) {
		showTab(id.toInt());
	}, _strip->lifetime());

	const auto latched = _protection.make_state<bool>(false);
	Core::App().screenshotProtection().addAmbientReason(
		controller->widget(),
		rpl::combine(
			shownValue(),
			_lists[0].list->protectedShownValue(),
			_lists[1].list->protectedShownValue()
		) | rpl::map([=](bool shown, bool forYou, bool added) {
			if (shown && (forYou || added)) {
				*latched = true;
			}
			return shown && *latched;
		}),
		_protection);

	_lists[_active].list->start();
}

NewsSection::~NewsSection() = default;

void NewsSection::setupList(int index, Api::NewsFeedType type) {
	const auto tab = _body->tab(index);
	const auto scroll = tab->add(
		object_ptr<Ui::ElasticScroll>(tab),
		style::margins(),
		style::al_justify);
	const auto list = scroll->setOwnedWidget(
		object_ptr<NewsList>(scroll, controller(), type)).data();
	_lists[index] = { .scroll = scroll, .list = list };

	scroll->setCustomWheelProcess([=](not_null<QWheelEvent*> e) {
		const auto phase = e->phase();
		const auto trailing = (phase == Qt::ScrollMomentum)
			|| (phase == Qt::ScrollEnd);
		if (type == Api::NewsFeedType::Added || !trailing) {
			list->_trailingWheel = false;
			list->retryLoading();
		} else if (!list->_trailingWheel) {
			list->_trailingWheel = true;
			Ui::PostponeCall(list, [=] {
				list->_trailingWheel = false;
			});
		}
		return false;
	});

	scroll->scrolls(
	) | rpl::on_next([=] {
		updateListVisibleArea(index);
	}, lifetime());

	list->heightValue(
	) | rpl::on_next([=] {
		updateListVisibleArea(index);
	}, lifetime());

	list->scrollToRequests(
	) | rpl::on_next([=](int top) {
		scroll->scrollToY(top);
	}, lifetime());
}

void NewsSection::showTab(int index) {
	if (_active == index) {
		return;
	}
	_active = index;
	_strip->setActiveTab(QString::number(index));
	_lists[index].list->start();
	_body->showTab(index);
}

bool NewsSection::showInternal(
		not_null<Window::SectionMemento*> memento,
		const Window::SectionShow &params) {
	return dynamic_cast<NewsMemento*>(memento.get()) != nullptr;
}

bool NewsSection::showBackInternal() {
	if (!_topBar->searchMode()) {
		return false;
	}
	closeSearch();
	return true;
}

void NewsSection::checkActivation() {
	_lists[_active].list->checkActivation();
}

bool NewsSection::floatPlayerHandleWheelEvent(QEvent *e) {
	return _lists[_active].scroll->viewportEvent(e);
}

QRect NewsSection::floatPlayerAvailableRect() {
	return mapToGlobal(_body->geometry());
}

void NewsSection::resizeEvent(QResizeEvent *e) {
	updateControlsGeometry();
}

void NewsSection::paintEvent(QPaintEvent *e) {
	if (animatingShow()) {
		SectionWidget::paintEvent(e);
		return;
	}
	auto p = QPainter(this);
	p.fillRect(e->rect(), st::dialogsBg);
}

void NewsSection::keyPressEvent(QKeyEvent *e) {
	if (e->key() != Qt::Key_Escape) {
		e->ignore();
		return;
	}
	e->accept();
	if (!showBackInternal()) {
		requestClose();
	}
}

void NewsSection::showFinishedHook() {
	for (auto i = 0; i != kTabsCount; ++i) {
		updateListVisibleArea(i);
	}
}

void NewsSection::doSetInnerFocus() {
	if (_topBar->isHidden() || !_topBar->searchSetFocus()) {
		setFocus();
	}
}

void NewsSection::updateControlsGeometry() {
	const auto topDelta = takeTopDelta();
	_topBar->resizeToWidth(width());

	const auto stripLeft = st::newsRowPadding.left()
		- st::infoProfileTabsStrip.margin.left();
	const auto stripRight = st::newsRowPadding.right()
		- st::infoProfileTabsStrip.margin.right();
	_strip->resizeToWidth(std::max(width() - stripLeft - stripRight, 0));
	_strip->moveToLeft(stripLeft, _topBar->height());

	const auto top = _topBar->height() + _strip->height();
	const auto bodyHeight = std::max(height() - top, 0);
	for (const auto &[scroll, list] : _lists) {
		list->resizeToWidth(width());

		const auto wasScrollTop = scroll->scrollTop();
		const auto newScrollTop = (!wasScrollTop
			|| (topDelta < 0 && wasScrollTop < 0))
			? wasScrollTop
			: (wasScrollTop + topDelta);
		scroll->setFixedHeight(bodyHeight);
		if (newScrollTop != wasScrollTop) {
			scroll->scrollToY(newScrollTop);
		}
	}
	_body->setFixedHeight(bodyHeight);
	_body->resizeToWidth(width());
	_body->moveToLeft(0, top);
	for (auto i = 0; i != kTabsCount; ++i) {
		updateListVisibleArea(i);
	}
}

void NewsSection::updateListVisibleArea(int index) {
	const auto &[scroll, list] = _lists[index];
	const auto top = scroll->scrollTop();
	list->setVisibleTopBottom(top, top + scroll->height());
}

void NewsSection::closeSearch() {
	_topBar->toggleSearch(false);
	setFocus();
}

void NewsSection::requestClose() {
	controller()->content()->closeFirstSection(anim::type::normal);
}

} // namespace Dialogs
