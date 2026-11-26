/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "info/profile/info_profile_widget.h"

#include "base/event_filter.h"
#include "data/data_channel.h"
#include "data/data_forum_topic.h"
#include "data/data_peer.h"
#include "data/data_saved_sublist.h"
#include "data/data_user.h"
#include "dialogs/ui/dialogs_stories_content.h"
#include "history/history.h"
#include "info/profile/tabs/info_profile_tabs_host.h"
#include "info/profile/info_profile_bot_widget_page.h"
#include "info/profile/info_profile_inner_widget.h"
#include "info/profile/info_profile_members.h"
#include "info/settings/info_settings_widget.h"
#include "info/info_controller.h"
#include "lang/lang_keys.h"
#include "ui/widgets/scroll_area.h"
#include "ui/ui_utility.h"

#include <QtWidgets/QApplication>
#include <QtWidgets/QScrollBar>

namespace Info::Settings {
struct SectionCustomTopBarData;
} // namespace Info::Settings

namespace Info::Profile {

using Info::Settings::SectionCustomTopBarData;

Memento::Memento(not_null<Controller*> controller)
: Memento(
	controller->peer(),
	controller->topic(),
	controller->sublist(),
	controller->migratedPeerId(),
	{ v::null }) {
}

Memento::Memento(
	not_null<PeerData*> peer,
	PeerId migratedPeerId,
	Origin origin)
: Memento(peer, nullptr, nullptr, migratedPeerId, origin) {
}

Memento::Memento(
	not_null<PeerData*> peer,
	Data::ForumTopic *topic,
	Data::SavedSublist *sublist,
	PeerId migratedPeerId,
	Origin origin)
: ContentMemento(peer, topic, sublist, migratedPeerId)
, _origin(origin) {
}

Memento::Memento(not_null<Data::ForumTopic*> topic)
: ContentMemento(topic->peer(), topic, nullptr, 0) {
}

Memento::Memento(not_null<Data::SavedSublist*> sublist)
: ContentMemento(sublist->owningHistory()->peer, nullptr, sublist, 0) {
}

Memento::Memento(not_null<Data::SavedMessages*> savedMessages)
: ContentMemento(savedMessages) {
}

Info::Section Memento::section() const {
	return Info::Section(Info::Section::Type::Profile);
}

object_ptr<ContentWidget> Memento::createWidget(
		QWidget *parent,
		not_null<Controller*> controller,
		const QRect &geometry) {
	const auto plain = !topic()
		&& !sublist()
		&& !savedMessages()
		&& !_nativeProfile;
	const auto user = plain ? peer()->asUser() : nullptr;
	const auto bot = user ? user->asBot() : nullptr;
	if (bot && !inPlaceRefresh()) {
		bot->updateFullForced();
	}
	const auto page = bot ? LookupBotWidgetPage(bot) : std::nullopt;
	auto result = object_ptr<ContentWidget>(nullptr);
	if (page) {
		auto widget = object_ptr<BotWidgetPage>(parent, controller, *page);
		widget->setInternalState(geometry, this);
		result = std::move(widget);
	} else {
		auto widget = object_ptr<Widget>(parent, controller, _origin);
		widget->setInternalState(geometry, this);
		result = std::move(widget);
	}
	if (user) {
		WatchBotWidgetChanges(
			result.data(),
			controller,
			user,
			page ? &*page : nullptr);
	}
	return result;
}

void Memento::setMembersState(std::unique_ptr<MembersState> state) {
	_membersState = std::move(state);
}

std::unique_ptr<MembersState> Memento::membersState() {
	return std::move(_membersState);
}

void Memento::setTabsState(std::unique_ptr<TabsState> state) {
	_tabsState = std::move(state);
}

std::unique_ptr<TabsState> Memento::tabsState() {
	return std::move(_tabsState);
}

void Memento::setNativeProfile(bool native) {
	_nativeProfile = native;
}

bool Memento::nativeProfile() const {
	return _nativeProfile;
}

Memento::~Memento() = default;

Widget::Widget(
	QWidget *parent,
	not_null<Controller*> controller,
	Origin origin)
: ContentWidget(parent, controller)
, _inner(UseClassicProfileScroll()
	? setupFlexibleInnerWidget(
		object_ptr<InnerWidget>(this, controller, origin),
		_flexibleScroll)
	: setInnerWidget(
		object_ptr<InnerWidget>(this, controller, origin)))
, _pinnedToTop(_inner->createPinnedToTop(this))
, _pinnedToBottom(_inner->createPinnedToBottom(this)) {
	controller->setSearchEnabledByContent(false);

	const auto classic = UseClassicProfileScroll();
	const auto tabs = (_inner->tabsHost() != nullptr);
	const auto flexible = _pinnedToTop
		&& _pinnedToTop->minimumHeight()
		&& _inner->hasFlexibleTopBar();
	if (classic) {
		_inner->move(0, 0);
	}

	_inner->scrollToRequests(
	) | rpl::on_next([this](Ui::ScrollToRequest request) {
		const auto reserve = innerTopReserve();
		if (request.ymin < 0) {
			scrollTopRestore(
				std::min(scrollTopSave(), request.ymax + reserve));
		} else {
			scrollTo({
				request.ymin + reserve,
				(request.ymax < 0) ? -1 : (request.ymax + reserve),
			});
		}
	}, lifetime());

	_inner->backRequest() | rpl::on_next([=] {
		checkBeforeClose([=] { controller->showBackFromStack(); });
	}, _inner->lifetime());

	setSwipeInterceptor([this](Ui::Controls::SwipeHandlerInitData data) {
		return swipeTabsFinishData(data);
	});

	if (!classic && flexible) {
		setupFlexibleRegularScroll(_inner, _pinnedToTop.get(), tabs);
	} else if (_pinnedToTop) {
		_inner->widthValue(
		) | rpl::on_next([=](int w) {
			_pinnedToTop->resizeToWidth(w);
			setScrollTopSkip(_pinnedToTop->height());
		}, _pinnedToTop->lifetime());

		_pinnedToTop->heightValue(
		) | rpl::on_next([=](int h) {
			setScrollTopSkip(h);
		}, _pinnedToTop->lifetime());
	}

	if (classic && flexible) {
		_flexibleScrollHelper = std::make_unique<FlexibleScrollHelper>(
			scroll(),
			_inner,
			_pinnedToTop.get(),
			[=](QMargins margins) {
				ContentWidget::setPaintPadding(std::move(margins));
			},
			[=](rpl::producer<not_null<QEvent*>> &&events) {
				ContentWidget::setViewport(std::move(events));
			},
			_flexibleScroll,
			tabs);
	}

	if (_pinnedToBottom) {
		const auto processHeight = [=] {
			setScrollBottomSkip(_pinnedToBottom->height());
			_pinnedToBottom->moveToLeft(
				_pinnedToBottom->x(),
				height() - _pinnedToBottom->height());
		};

		_inner->sizeValue(
		) | rpl::on_next([=](const QSize &s) {
			_pinnedToBottom->resizeToWidth(s.width());
		}, _pinnedToBottom->lifetime());

		rpl::combine(
			_pinnedToBottom->heightValue(),
			heightValue()
		) | rpl::on_next(processHeight, _pinnedToBottom->lifetime());
	}

	if (const auto host = _inner->tabsHost()) {
		const auto wheels = lifetime().make_state<rpl::event_stream<>>();
		base::install_event_filter(scroll()->viewport(), [=](
				not_null<QEvent*> e) {
			if (e->type() == QEvent::Wheel) {
				wheels->fire({});
			}
			return base::EventFilterResult::Continue;
		});
		host->trackVerticalScroll(rpl::merge(
			scroll()->scrollTopChanges() | rpl::to_empty,
			wheels->events()));
		scroll()->scrollTopValue(
		) | rpl::on_next([=](int scrollTop) {
			host->setScrolledToTop(scrollTop <= 0);
		}, lifetime());
	}

	setupTabsStripFloat();
}

void Widget::setupTabsStripFloat() {
	const auto host = _inner->tabsHost();
	if (!host || !_pinnedToTop) {
		return;
	}
	_tabsHost = base::make_weak(host);
	_tabsStrip = base::make_weak(host->stripWidget().get());
	_inner->tabsDockedValue(
	) | rpl::distinct_until_changed(
	) | rpl::on_next([=](bool docked) {
		const auto host = _tabsHost.get();
		const auto strip = _tabsStrip.get();
		if (!host || !strip) {
			return;
		}
		if (docked) {
			if (!_tabsStripFloat) {
				_tabsStripFloat = base::make_unique_q<Ui::RpWidget>(this);
				ContentWidget::setViewport(_tabsStripFloat->events(
				) | rpl::filter([](not_null<QEvent*> e) {
					return (e->type() == QEvent::Wheel);
				}));
			}
			strip->setParent(_tabsStripFloat.get());
			strip->moveToLeft(0, 0);
			strip->show();
			_tabsStripFloat->show();
			_tabsStripFloat->raise();
			updateTabsStripFloatGeometry();
		} else if (_tabsStripFloat) {
			_tabsStripFloat->hide();
			host->returnStrip();
		}
	}, lifetime());

	rpl::combine(
		widthValue(),
		host->stripWidget()->heightValue(),
		host->stripWidget()->naturalWidthValue()
	) | rpl::on_next([=] {
		updateTabsStripFloatGeometry();
	}, lifetime());
}

void Widget::updateTabsStripFloatGeometry() {
	const auto strip = _tabsStrip.get();
	if (!strip
		|| !_tabsStripFloat
		|| _tabsStripFloat->isHidden()
		|| !_pinnedToTop) {
		return;
	}
	const auto stripWidth = std::min(strip->naturalWidth(), width());
	strip->resizeToWidth(stripWidth);
	strip->moveToLeft(0, 0);
	_tabsStripFloat->setGeometry(
		(width() - stripWidth) / 2,
		_pinnedToTop->minimumHeight(),
		stripWidth,
		strip->height());
}

auto Widget::swipeTabsFinishData(Ui::Controls::SwipeHandlerInitData data)
-> Ui::Controls::SwipeHandlerFinishData {
	const auto host = _inner->tabsHost();
	if (!host) {
		return {};
	}
	const auto shift = Ui::MapFrom(_inner, host, QPoint());
	const auto body = host->bodyGeometry().translated(shift);
	if (!body.contains(data.cursorPosition)) {
		return {};
	}
	const auto toNextTab = (data.direction == Qt::LeftToRight);
	auto callback = host->prepareSwitch(toNextTab);
	return callback
		? Ui::Controls::DefaultSwipeBackHandlerFinishData(
			std::move(callback))
		: Ui::Controls::SwipeHandlerFinishData();
}

void Widget::setInnerFocus() {
	_inner->setFocus();
}

void Widget::enableBackButton() {
	_inner->enableBackButton();
}

void Widget::showFinished() {
	_inner->showFinished();
}

void Widget::checkBeforeCloseByEscape(Fn<void()> close) {
	_inner->checkBeforeCloseByEscape([=] {
		ContentWidget::checkBeforeCloseByEscape(close);
	});
}

bool Widget::searchAvailable() const {
	return _inner->searchAvailable();
}

void Widget::showSearch() {
	_inner->showSearch();
}

rpl::producer<QString> Widget::title() {
	// Profile sections draw their own top bar, it never asks for this.
	return rpl::never<QString>();
}

rpl::producer<Dialogs::Stories::Content> Widget::titleStories() {
	const auto peer = controller()->key().peer();
	if (peer && !peer->isChat()) {
		return Dialogs::Stories::LastForPeer(peer);
	}
	return nullptr;
}

bool Widget::showInternal(not_null<ContentMemento*> memento) {
	if (!controller()->validateMementoPeer(memento)) {
		return false;
	}
	if (auto profileMemento = dynamic_cast<Memento*>(memento.get())) {
		if ((profileMemento->savedMessages()
				!= controller()->key().savedMessages())
			|| (profileMemento->nativeProfile() != _nativeProfile)) {
			// The Saved Messages page and the self profile page
			// are built differently, so a new content is required.
			return false;
		}
		restoreState(profileMemento);
		return true;
	}
	return false;
}

void Widget::setInternalState(
		const QRect &geometry,
		not_null<Memento*> memento) {
	_nativeProfile = memento->nativeProfile();
	setGeometry(geometry);
	Ui::SendPendingMoveResizeEvents(this);
	restoreState(memento);
}

std::shared_ptr<ContentMemento> Widget::doCreateMemento() {
	const auto savedMessages = controller()->key().savedMessages();
	auto result = savedMessages
		? std::make_shared<Memento>(savedMessages)
		: std::make_shared<Memento>(controller());
	result->setNativeProfile(_nativeProfile);
	saveState(result.get());
	return result;
}

void Widget::saveState(not_null<Memento*> memento) {
	memento->setScrollTop(scrollTopSave());
	_inner->saveState(memento);
}

void Widget::restoreState(not_null<Memento*> memento) {
	_inner->restoreState(memento);
	scrollTopRestore(memento->scrollTop());
}

} // namespace Info::Profile
