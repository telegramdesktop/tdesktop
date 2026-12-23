/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "dialogs/dialogs_news_section.h"

#include "api/api_news_feed.h"
#include "api/api_news_settings.h"
#include "apiwrap.h"
#include "base/event_filter.h"
#include "base/unique_qptr.h"
#include "core/application.h"
#include "core/core_screenshot_protection.h"
#include "dialogs/ui/dialogs_pill.h"
#include "dialogs/dialogs_news_interests.h"
#include "dialogs/dialogs_news_list.h"
#include "info/profile/tabs/info_profile_tabs_strip.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "mainwidget.h"
#include "mainwindow.h"
#include "settings/sections/settings_news.h"
#include "ui/controls/button_context_menu.h"
#include "ui/effects/animations.h"
#include "ui/effects/panel_animation.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/elastic_scroll.h"
#include "ui/widgets/popup_menu.h"
#include "ui/widgets/shadow.h"
#include "ui/widgets/sliding_tabs.h"
#include "ui/wrap/fade_wrap.h"
#include "ui/wrap/vertical_layout.h"
#include "ui/painter.h"
#include "ui/ui_utility.h"
#include "window/window_controller.h"
#include "window/window_separate_id.h"
#include "window/window_session_controller.h"

#include <QtGui/QWindow>
#include <QtWidgets/QApplication>

#include "styles/style_chat.h"
#include "styles/style_dialogs.h"
#include "styles/style_info.h"
#include "styles/style_menu_icons.h"
#include "styles/style_widgets.h"

// Named a friend by QEvent for QtTest, QtWebEngine borrows it as well.
class QSpontaneKeyEvent {
public:
	static void SetSpontaneous(not_null<QEvent*> e) {
		e->setSpontaneous();
	}

};

namespace Dialogs {
namespace {

constexpr auto kSearchRequestDelay = crl::time(900);
constexpr auto kSettingsSavedDuration = crl::time(4000);

struct TouchContact {
	QPoint position;
	bool moved = false;
};

struct TouchScreenFrame {
	QPointer<const QPointingDevice> device;
	base::flat_map<int, TouchContact> contacts;
	int retriedTabs = 0;
};

struct TouchWindow {
	std::vector<TouchScreenFrame> frames;
	base::unique_qptr<QObject> filter;
};

[[nodiscard]] int ShiftedScrollTop(int scrollTop, int topDelta) {
	return (!scrollTop || (topDelta < 0 && scrollTop < 0))
		? scrollTop
		: (scrollTop + topDelta);
}

void ObserveTouchFrame(
		not_null<TouchWindow*> touches,
		not_null<QEvent*> e) {
	const auto type = e->type();
	if (type != QEvent::TouchBegin
		&& type != QEvent::TouchUpdate
		&& type != QEvent::TouchEnd
		&& type != QEvent::TouchCancel) {
		return;
	}
	const auto touch = static_cast<QTouchEvent*>(e.get());
	const auto device = touch->pointingDevice();
	auto &frames = touches->frames;
	if (!device) {
		if (type == QEvent::TouchCancel) {
			frames.clear();
		}
		return;
	} else if (device->type() != QInputDevice::DeviceType::TouchScreen) {
		return;
	}
	auto previous = base::flat_map<int, TouchContact>();
	for (auto &frame : frames) {
		if (frame.device == device) {
			previous = std::move(frame.contacts);
		}
	}
	const auto outdated = [&](const TouchScreenFrame &frame) {
		return !frame.device || (frame.device == device);
	};
	frames.erase(ranges::remove_if(frames, outdated), end(frames));
	if (type == QEvent::TouchCancel) {
		return;
	}
	auto contacts = base::flat_map<int, TouchContact>();
	for (const auto &point : touch->points()) {
		const auto state = point.state();
		if (state == QEventPoint::State::Released) {
			continue;
		}
		const auto position = point.globalPosition().toPoint();
		const auto i = previous.find(point.id());
		contacts.emplace(point.id(), TouchContact{
			.position = position,
			.moved = (state != QEventPoint::State::Pressed)
				&& (i != end(previous))
				&& (i->second.position != position),
		});
	}
	if (!contacts.empty()) {
		frames.push_back({
			.device = device,
			.contacts = std::move(contacts),
		});
	}
}

void WatchTouchWindow(
		not_null<TouchWindow*> touches,
		not_null<QWidget*> window) {
	const auto handle = window->windowHandle();
	if (touches->filter && touches->filter->parent() == handle) {
		return;
	}
	touches->frames.clear();
	touches->filter = nullptr;
	if (handle) {
		touches->filter.reset(base::install_event_filter(
			handle,
			[=](not_null<QEvent*> e) {
				ObserveTouchFrame(touches, e);
				return base::EventFilterResult::Continue;
			}));
	}
}

[[nodiscard]] bool TakeTouchMove(
		not_null<TouchWindow*> touches,
		not_null<QTouchEvent*> e,
		int tab) {
	if (e->type() != QEvent::TouchUpdate || e->points().isEmpty()) {
		return false;
	}
	const auto device = e->pointingDevice();
	const auto id = e->points().front().id();
	for (auto &frame : touches->frames) {
		if (frame.device != device) {
			continue;
		}
		const auto i = frame.contacts.find(id);
		if (i == end(frame.contacts)
			|| !i->second.moved
			|| (frame.retriedTabs & tab)) {
			return false;
		}
		frame.retriedTabs |= tab;
		return true;
	}
	return false;
}

[[nodiscard]] object_ptr<Ui::ElasticScroll> &KeptForYou(
		not_null<Main::Session*> session) {
	static auto Map = base::flat_map<
		not_null<Main::Session*>,
		object_ptr<Ui::ElasticScroll>>();
	auto i = Map.find(session);
	if (i == end(Map)) {
		i = Map.emplace(session, nullptr).first;
		session->lifetime().add([=] { Map.remove(session); });
	}
	return i->second;
}

void FinishWheelGesture(not_null<Ui::ElasticScroll*> scroll) {
	scroll->returnToOverscrollDefaults();

	auto end = QWheelEvent(
		QPointF(),
		QPointF(),
		QPoint(),
		QPoint(),
		Qt::NoButton,
		QGuiApplication::keyboardModifiers(),
		Qt::ScrollEnd,
		false);
	QSpontaneKeyEvent::SetSpontaneous(&end);

	// Qt releases the grab before filtering, even if another widget owns it.
	const auto filter = base::unique_qptr<QObject>(
		base::install_event_filter(qApp, [](not_null<QEvent*> e) {
			return (e->type() == QEvent::Wheel)
				? base::EventFilterResult::Cancel
				: base::EventFilterResult::Continue;
		}));
	const auto popup = QApplication::activePopupWidget();
	qApp->notify(popup ? popup : scroll.get(), &end);
}

} // namespace

class NewsSection::TopBar final : public Ui::RpWidget {
public:
	TopBar(
		QWidget *parent,
		not_null<Api::NewsSettings*> settings,
		bool withBack);

	[[nodiscard]] rpl::producer<> backRequests() const;
	[[nodiscard]] rpl::producer<> searchCancelRequests() const;
	[[nodiscard]] rpl::producer<QString> searchQueryValue() const;
	[[nodiscard]] rpl::producer<> searchSubmits() const;
	[[nodiscard]] rpl::producer<> settingsRequests() const;
	[[nodiscard]] rpl::producer<bool> expandedValue() const;
	[[nodiscard]] not_null<Ui::IconButton*> menuToggle() const;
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
	void showMenu();

	object_ptr<Ui::IconButton> _back;
	object_ptr<Ui::IconButton> _expand;
	object_ptr<Ui::IconButton> _menuToggle;
	object_ptr<Ui::InputField> _searchField = { nullptr };
	object_ptr<Ui::CrossButton> _searchCancel = { nullptr };
	base::unique_qptr<Ui::PopupMenu> _menu;
	Ui::Animations::Simple _searchShown;
	rpl::event_stream<> _backRequests;
	rpl::event_stream<> _searchCancelRequests;
	rpl::event_stream<> _searchSubmits;
	rpl::event_stream<> _settingsRequests;
	rpl::variable<QString> _searchQuery;
	rpl::variable<bool> _expanded;
	QString _title;
	bool _searchMode = false;

};

NewsSection::TopBar::TopBar(
	QWidget *parent,
	not_null<Api::NewsSettings*> settings,
	bool withBack)
: RpWidget(parent)
, _back(this, st::historyTopBarBack)
, _expand(this, st::topBarSearch)
, _menuToggle(this, st::topBarMenuToggle) {
	setAttribute(Qt::WA_OpaquePaintEvent);

	_back->setVisible(withBack);
	_back->setClickedCallback([=] {
		InvokeQueued(_back.data(), [=] {
			_backRequests.fire({});
		});
	});
	_back->setAccessibleName(tr::lng_go_back(tr::now));
	_expanded = settings->expandedViewValue(
	) | rpl::map([](std::optional<bool> expanded) {
		return expanded.value_or(false);
	});
	_expand->setClickedCallback([=] {
		settings->saveExpandedView(!_expanded.current(), nullptr, nullptr);
	});
	_expanded.value(
	) | rpl::on_next([=](bool expanded) {
		_expand->setIconOverride(
			expanded ? &st::newsCollapseIcon : &st::newsExpandIcon,
			expanded ? &st::newsCollapseIconOver : &st::newsExpandIconOver);
		_expand->setAccessibleName(expanded
			? tr::lng_sr_news_collapse(tr::now)
			: tr::lng_sr_news_expand(tr::now));
	}, lifetime());
	_menuToggle->setClickedCallback([=] {
		showMenu();
	});
	_menuToggle->setAccessibleName(tr::lng_sr_news_menu(tr::now));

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

rpl::producer<QString> NewsSection::TopBar::searchQueryValue() const {
	return _searchQuery.value();
}

rpl::producer<> NewsSection::TopBar::searchSubmits() const {
	return _searchSubmits.events();
}

rpl::producer<> NewsSection::TopBar::settingsRequests() const {
	return _settingsRequests.events();
}

rpl::producer<bool> NewsSection::TopBar::expandedValue() const {
	return _expanded.value();
}

not_null<Ui::IconButton*> NewsSection::TopBar::menuToggle() const {
	return _menuToggle.data();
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
		_searchField->changes(
		) | rpl::on_next([=] {
			if (_searchMode) {
				_searchQuery = _searchField->getLastText();
			}
		}, _searchField->lifetime());
		_searchField->submits(
		) | rpl::on_next([=] {
			_searchSubmits.fire({});
		}, _searchField->lifetime());
	}
	_searchQuery = shown ? _searchField->getLastText() : QString();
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
	auto p = QPainter(this);
	p.fillRect(e->rect(), st::topBarBg);

	const auto shift = searchTop() + height();
	if (shift >= height()) {
		return;
	}
	const auto left = titleLeft();
	const auto rightTaken = _menuToggle->width()
		+ st::topBarSkip
		+ _expand->width()
		+ st::topBarCallSkip;
	const auto available = std::max(
		width() - left - rightTaken - st::topBarNameRightPadding,
		0);
	const auto &font = st::historySavedFont;
	const auto text = (font->width(_title) > available)
		? font->elided(_title, available)
		: _title;
	p.setPen(st::dialogsNameFg);
	p.setFont(font);
	Ui::DrawTextLeft(
		p,
		left,
		shift + (height() - font->height) / 2,
		width(),
		text);
}

int NewsSection::TopBar::titleLeft() const {
	return _back->isHidden()
		? st::topBarArrowPadding.right()
		: (_back->width() + st::normalFont->spacew);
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
	_menuToggle->moveToRight(0, top + height());
	_expand->moveToRight(
		_menuToggle->width() + st::topBarSkip,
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

void NewsSection::TopBar::showMenu() {
	if (_menu) {
		return;
	}
	_menu = base::make_unique_q<Ui::PopupMenu>(this, st::popupMenuWithIcons);
	_menu->setDestroyedCallback(crl::guard(this, [=, menu = _menu.get()] {
		if (_menu == menu) {
			_menuToggle->setForceRippled(false);
			Ui::SendSynteticMouseEvent(
				_menuToggle.data(),
				QEvent::MouseMove,
				Qt::NoButton);
		}
	}));
	_menuToggle->setForceRippled(true);
	Ui::KeepHoveredWhileShown(_menuToggle.data(), _menu.get());
	_menu->addAction(
		tr::lng_dlg_filter(tr::now),
		[=] { toggleSearch(true); },
		&st::menuIconSearch);
	_menu->addAction(
		tr::lng_menu_settings(tr::now),
		[=] { _settingsRequests.fire({}); },
		&st::menuIconSettings);
	_menu->setForcedOrigin(Ui::PanelAnimation::Origin::TopRight);
	_menu->popup(Ui::PopupMenu::ConstrainToParentScreen(
		_menu,
		mapToGlobal(QPoint(
			width()
				+ st::topBarMenuPosition.x()
				+ Ui::BoxShadow::ExtendFor(_menu->st().shadow).right(),
			st::topBarMenuPosition.y()))));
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
, _topBar(
	this,
	&controller->session().api().newsSettings(),
	controller->windowId().type != Window::SeparateType::News)
, _body(this, kTabsCount, st::dialogsBg)
, _stripBand(this)
, _strip(
	_stripBand.data(),
	st::infoProfileTabsStrip,
	Info::Profile::TabsStrip::WidthMode::Equal)
, _searchTimer([=] { sendSearch(); }) {
	setAttribute(Qt::WA_OpaquePaintEvent);

	_stripBand->paintOn([=](QPainter &p) {
		const auto &margin = st::infoProfileTabsStrip.margin;
		const auto island = _strip->height() - margin.top() - margin.bottom();
		PaintTopFade(
			p,
			_stripBand->width(),
			margin.top() + island / 2,
			st::dialogsBg->c);
	});

	_topBar->backRequests(
	) | rpl::on_next([=] {
		requestClose();
	}, lifetime());

	_topBar->searchCancelRequests(
	) | rpl::on_next([=] {
		closeSearch();
	}, lifetime());

	const auto touches = lifetime().make_state<TouchWindow>();

	_topBar->settingsRequests(
	) | rpl::on_next([=] {
		controller->showSettings(Settings::NewsId());
	}, lifetime());

	_active = controller->session().api().newsSettings().openAdded() ? 1 : 0;
	setupList(0, Api::NewsFeedType::ForYou);
	setupList(1, Api::NewsFeedType::Added);
	setupSearch();

	_topBar->expandedValue(
	) | rpl::on_next([=](bool expanded) {
		for (const auto &[scroll, list] : _lists) {
			list->setExpanded(expanded);
		}
		_results.list->setExpanded(expanded);
	}, lifetime());

	for (auto i = 0; i != kTabsCount; ++i) {
		const auto list = _lists[i].list;
		const auto tab = (1 << i);
		_lists[i].scroll->setCustomTouchProcess([=](
				not_null<QTouchEvent*> e) {
			if (TakeTouchMove(touches, e, tab)) {
				list->retryLoading();
			}
			return false;
		});
	}
	events(
	) | rpl::on_next([=](not_null<QEvent*> e) {
		if (e->type() == QEvent::Show) {
			WatchTouchWindow(touches, window());
		} else if (e->type() == QEvent::Hide
			&& controller->adaptive().isOneColumn()
			&& controller->mainSectionShown()) {
			_lists[0].list->_returned = true;
		}
	}, lifetime());

	_body->showTab(_active, anim::type::instant);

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
			_lists[1].list->protectedShownValue(),
			_results.list->protectedShownValue()
		) | rpl::map([=](bool shown, bool forYou, bool added, bool found) {
			if (shown && (forYou || added || found)) {
				*latched = true;
			}
			return shown && *latched;
		}),
		_protection);

	_lists[_active].list->start();
}

NewsSection::~NewsSection() {
	keepForYou();
}

Fn<void()> NewsSection::startSettingsVisit() {
	retireSettingsSaved();
	return crl::guard(&_settingsSavedGuard, [=] {
		showSettingsSaved();
	});
}

void NewsSection::retireSettingsSaved() {
	invalidate_weak_ptrs(&_settingsSavedGuard);
	_settingsSavedPending = false;
	_settingsSaved.hide(anim::type::instant);
}

void NewsSection::showSettingsSaved() {
	if (animatingShow()) {
		_settingsSavedPending = true;
		return;
	}
	const auto &tip = st::newsSettingsSavedTooltip;
	const auto available = width()
		- tip.margin.left()
		- tip.margin.right()
		- tip.padding.left()
		- tip.padding.right();
	if (isHidden()
		|| _topBar->searchMode()
		|| controller()->activeLayerSection()
		|| available <= st::defaultImportantTooltipLabel.minWidth) {
		return;
	}
	_settingsSaved.show({
		.parent = this,
		.target = _topBar->menuToggle(),
		.text = tr::lng_news_settings_saved(tr::rich),
		.side = RectPart::Bottom,
		.maxWidth = available,
		.duration = kSettingsSavedDuration,
		.st = &tip,
	});
}

void NewsSection::reloadAdded() {
	_lists[1].list->reload();
}

void NewsSection::setupList(int index, Api::NewsFeedType type) {
	const auto tab = _body->tab(index);
	const auto listOf = [](not_null<Ui::ElasticScroll*> scroll) {
		return static_cast<NewsList*>(scroll->widget());
	};
	auto scroll = (type == Api::NewsFeedType::ForYou)
		? std::move(KeptForYou(&session()))
		: object_ptr<Ui::ElasticScroll>(nullptr);
	if (scroll && !listOf(scroll.data())->attach(controller())) {
		scroll.destroy();
	}
	const auto kept = (scroll.data() != nullptr);
	if (!kept) {
		scroll.create(tab);
	}
	const auto raw = tab->add(
		std::move(scroll),
		style::margins(),
		style::al_justify);
	_lists[index] = kept
		? List{ .scroll = raw, .list = listOf(raw) }
		: createTab(raw, type);
	const auto list = _lists[index].list;
	list->_tabSelected = [=] {
		return (_active == index) && _searchQuery.isEmpty();
	};
	const auto forYou = (type == Api::NewsFeedType::ForYou);
	base::install_event_filter(window(), [=](not_null<QEvent*> e) {
		const auto activated = forYou && (e->type() == QEvent::WindowActivate);
		if (activated) {
			const auto chatCovers = isHidden();
			list->_returned = chatCovers
				|| !controller()->window().locked();
		} else if (forYou && e->type() == QEvent::Hide) {
			list->_returned = true;
		}
		if (activated || e->type() == QEvent::WindowStateChange) {
			list->checkPreload();
		}
		return base::EventFilterResult::Continue;
	}, lifetime());
}

NewsSection::List NewsSection::createTab(
		not_null<Ui::ElasticScroll*> scroll,
		Api::NewsFeedType type) {
	const auto result = createList(
		scroll,
		type,
		st::infoProfileTabsStrip.height);
	const auto list = result.list;
	base::install_event_filter(scroll, [=](not_null<QEvent*> e) {
		if (e->type() != QEvent::KeyPress) {
			return base::EventFilterResult::Continue;
		}
		const auto key = static_cast<QKeyEvent*>(e.get())->key();
		if (key != Qt::Key_PageUp && key != Qt::Key_PageDown) {
			return base::EventFilterResult::Continue;
		}
		const auto page = list->readingHeight();
		const auto delta = (key == Qt::Key_PageUp) ? -page : page;
		scroll->scrollToY(scroll->scrollTop() + delta);
		return base::EventFilterResult::Cancel;
	});
	if (type == Api::NewsFeedType::ForYou) {
		list->setupSwipe(scroll);
		SetupNewPostsButton(result);
	}
	const auto save = Ui::CreateChild<NewsInterestsSaveButton>(
		scroll,
		list->saveStateValue());
	save->setClickedCallback([=] {
		if (const auto section = FindNewsSection(list->_session)) {
			list->save([=] { return section->startSettingsVisit(); });
		}
	});

	const auto fade = Ui::CreateChild<Ui::RpWidget>(scroll);
	fade->setAttribute(Qt::WA_TransparentForMouseEvents);
	fade->paintOn([=](QPainter &p) {
		PaintBottomFade(
			p,
			fade->width(),
			fade->height(),
			st::dialogsBg->c);
	});
	fade->lower();
	list->lower();
	rpl::combine(
		scroll->widthValue(),
		save->geometryValue()
	) | rpl::on_next([=](int width, QRect button) {
		const auto skip = st::newsInterestsSaveBottom;
		fade->setGeometry(
			0,
			button.y() - skip,
			width,
			button.height() + 2 * skip);
	}, fade->lifetime());
	fade->showOn(save->shownValue());
	return result;
}

void NewsSection::SetupNewPostsButton(const List &tab) {
	const auto scroll = tab.scroll;
	const auto list = tab.list;
	const auto wrap = Ui::CreateChild<Ui::FadeWrap<Ui::RoundButton>>(
		scroll,
		object_ptr<Ui::RoundButton>(
			scroll,
			tr::lng_news_new_posts(),
			st::newsNewPostsButton));

	rpl::combine(
		scroll->widthValue(),
		wrap->widthValue()
	) | rpl::on_next([=](int width, int buttonWidth) {
		const auto &strip = st::infoProfileTabsStrip;
		wrap->moveToLeft(
			(width - buttonWidth) / 2,
			strip.height - strip.margin.bottom() + st::newsNewPostsSkip);
	}, wrap->lifetime());

	list->_unseen.value(
	) | rpl::map(
		rpl::mappers::_1 > 0
	) | rpl::distinct_until_changed(
	) | rpl::on_next([=](bool shown) {
		wrap->toggle(
			shown,
			scroll->isVisible() ? anim::type::normal : anim::type::instant);
	}, wrap->lifetime());

	const auto move = [=](int top) {
		list->_correctingScroll = true;
		scroll->scrollToY(top);
		list->_correctingScroll = false;
	};
	const auto animation = wrap->lifetime().make_state<
		Ui::Animations::Simple>();
	wrap->entity()->setClickedCallback([=] {
		animation->stop();
		list->_autoLoad = false;
		const auto from = std::min(scroll->scrollTop(), scroll->height());
		move(from);
		animation->start([=](float64 value) {
			const auto top = int(base::SafeRound(value));
			if (top < scroll->scrollTop()) {
				move(top);
			}
		}, from, 0, st::slideDuration, anim::sineInOut);
	});
}

NewsSection::List NewsSection::createList(
		not_null<Ui::ElasticScroll*> scroll,
		Api::NewsFeedType type,
		int topSkip) {
	const auto list = scroll->setOwnedWidget(
		object_ptr<NewsList>(scroll, controller(), type, topSkip)).data();
	const auto result = List{ .scroll = scroll, .list = list };

	scroll->setOverscrollEdges(nullptr, [=] {
		return list->_feed && list->_feed->full();
	});
	scroll->setCustomWheelProcess([=](not_null<QWheelEvent*> e) {
		const auto phase = e->phase();
		const auto generated = list->_tabSelected
			&& (e->source() == Qt::MouseEventSynthesizedByApplication);
		const auto trailing = generated
			|| (phase == Qt::ScrollMomentum)
			|| (phase == Qt::ScrollEnd);
		if (!trailing) {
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
		UpdateListVisibleArea(result);
	}, scroll->lifetime());

	list->heightValue(
	) | rpl::on_next([=] {
		UpdateListVisibleArea(result);
	}, list->lifetime());

	list->scrollToRequests(
	) | rpl::on_next([=](int top) {
		scroll->scrollToY(top);
	}, list->lifetime());

	return result;
}

void NewsSection::setupSearch() {
	_results = createList(
		Ui::CreateChild<Ui::ElasticScroll>(this),
		Api::NewsFeedType::ForYou);
	_results.scroll->hide();

	_topBar->searchQueryValue(
	) | rpl::on_next([=](const QString &text) {
		updateSearchQuery(text.trimmed());
	}, lifetime());

	_topBar->searchSubmits(
	) | rpl::on_next([=] {
		sendSearch();
	}, lifetime());
}

void NewsSection::keepForYou() {
	const auto [scroll, list] = _lists[0];
	if (!list->worthKeeping()) {
		return;
	}
	scroll->setCustomTouchProcess(nullptr);
	_body->tab(0)->detachRows();
	auto cancel = QTouchEvent(QEvent::TouchCancel);
	QCoreApplication::sendEvent(scroll, &cancel);
	list->park();
	scroll->setParent(nullptr);
	FinishWheelGesture(scroll);
	KeptForYou(&session()) = object_ptr<Ui::ElasticScroll>::fromRaw(scroll);
}

void NewsSection::showTab(int index) {
	if (_active == index) {
		return;
	}
	_active = index;
	controller()->session().api().newsSettings().saveSelectedTab(index == 1);
	_strip->setActiveTab(QString::number(index));
	_lists[index].list->start();
	_body->showTab(index);
}

void NewsSection::updateSearchQuery(const QString &query) {
	if (_searchQuery == query) {
		if (!query.isEmpty()) {
			_searchTimer.callOnce(kSearchRequestDelay);
		}
		return;
	}
	const auto toggled = (_searchQuery.isEmpty() != query.isEmpty());
	_searchQuery = query;
	_results.list->search(QString());
	if (_results.scroll->position().overscroll > 0) {
		_results.scroll->clearOverscroll();
	}
	_results.scroll->scrollToY(0);
	if (query.isEmpty()) {
		_searchTimer.cancel();
		if (window()->isActiveWindow()) {
			_lists[0].list->_returned = false;
		}
	} else {
		_searchTimer.callOnce(kSearchRequestDelay);
	}
	if (toggled) {
		updateSearchVisibility();
	}
}

void NewsSection::sendSearch() {
	_searchTimer.cancel();
	if (!_searchQuery.isEmpty()) {
		_results.list->search(_searchQuery);
	}
}

void NewsSection::updateSearchVisibility() {
	if (animatingShow()) {
		return;
	}
	const auto searching = !_searchQuery.isEmpty();
	_stripBand->setVisible(!searching);
	_body->setVisible(!searching);
	_results.scroll->setVisible(searching);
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

QPixmap NewsSection::grabForShowAnimation(
		const Window::SectionSlideParams &params) {
	updateSearchVisibility();
	return SectionWidget::grabForShowAnimation(params);
}

void NewsSection::checkActivation() {
	_lists[_active].list->checkActivation();
	_results.list->checkActivation();
}

bool NewsSection::floatPlayerHandleWheelEvent(QEvent *e) {
	const auto scroll = _searchQuery.isEmpty()
		? _lists[_active].scroll
		: _results.scroll;
	return scroll->viewportEvent(e);
}

QRect NewsSection::floatPlayerAvailableRect() {
	if (!_searchQuery.isEmpty()) {
		return mapToGlobal(_results.scroll->geometry());
	}
	const auto body = _body->geometry();
	const auto skip = std::min(_stripBand->height(), body.height());
	return mapToGlobal(body.adjusted(0, skip, 0, 0));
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
	// showFinished() has just shown every child.
	updateSearchVisibility();
	for (const auto &list : _lists) {
		UpdateListVisibleArea(list);
	}
	UpdateListVisibleArea(_results);
	if (base::take(_settingsSavedPending)) {
		showSettingsSaved();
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
	const auto stripHeight = _strip->height();

	const auto top = _topBar->height();
	_stripBand->setGeometryToLeft(0, top, width(), stripHeight);
	_strip->moveToLeft(stripLeft, 0);

	const auto bodyHeight = std::max(height() - top, 0);
	if (_lists[0].list->width() != width()) {
		_lists[0].scroll->setFixedHeight(bodyHeight);
	}
	for (const auto &[scroll, list] : _lists) {
		list->resizeToWidth(width());

		const auto wasScrollTop = scroll->scrollTop();
		const auto newScrollTop = ShiftedScrollTop(wasScrollTop, topDelta);
		scroll->setFixedHeight(bodyHeight);
		scroll->setBarTopInset(stripHeight);
		if (newScrollTop != wasScrollTop) {
			list->_correctingScroll = true;
			scroll->scrollToY(newScrollTop);
			list->_correctingScroll = false;
		}
	}
	_body->setFixedHeight(bodyHeight);
	_body->resizeToWidth(width());
	_body->moveToLeft(0, top);

	_results.list->resizeToWidth(width());
	const auto wasScrollTop = _results.scroll->scrollTop();
	const auto newScrollTop = ShiftedScrollTop(wasScrollTop, topDelta);
	_results.scroll->setGeometryToLeft(0, top, width(), bodyHeight);
	if (newScrollTop != wasScrollTop) {
		_results.scroll->scrollToY(newScrollTop);
	}

	for (const auto &list : _lists) {
		UpdateListVisibleArea(list);
	}
	UpdateListVisibleArea(_results);

	const auto &[scroll, list] = _lists[0];
	const auto scrollTopMax = scroll->scrollTopMax();
	if (scroll->scrollTop() > scrollTopMax
		&& !scroll->position().overscroll
		&& !list->_anchor.row) {
		list->_correctingScroll = true;
		scroll->scrollToY(scrollTopMax);
		list->_correctingScroll = false;
	}
}

void NewsSection::UpdateListVisibleArea(const List &list) {
	const auto top = list.scroll->scrollTop();
	list.list->setVisibleTopBottom(top, top + list.scroll->height());
}

void NewsSection::closeSearch() {
	_topBar->toggleSearch(false);
	setFocus();
}

void NewsSection::requestClose() {
	controller()->content()->closeFirstSection(anim::type::normal);
}

NewsSection *FindNewsSection(not_null<Main::Session*> session) {
	for (const auto &window : session->windows()) {
		if (const auto main = window->widget()->sessionContent()) {
			if (const auto section = dynamic_cast<NewsSection*>(
					main->firstSection())) {
				return section;
			}
		}
	}
	return nullptr;
}

} // namespace Dialogs
