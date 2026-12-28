/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "info/info_wrap_widget.h"

#include "boxes/keys_legend.h"
#include "boxes/peer_list_box.h"
#include "calls/calls_instance.h"
#include "core/application.h"
#include "core/shortcuts.h"
#include "data/data_changes.h"
#include "data/data_download_manager.h"
#include "data/data_forum_topic.h"
#include "data/data_saved_sublist.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "info/media/info_media_widget.h"
#include "info/profile/info_profile_values.h"
#include "info/profile/info_profile_widget.h"
#include "info/info_content_widget.h"
#include "info/info_controller.h"
#include "info/info_memento.h"
#include "info/info_top_bar.h"
#include "info/info_wide_settings.h"
#include "lang/lang_keys.h"
#include "lang/lang_numbers_animation.h"
#include "main/main_session.h"
#include "mainwidget.h"
#include "menu/menu_send.h"
#include "settings/sections/settings_chat.h"
#include "settings/sections/settings_gift_market.h"
#include "settings/sections/settings_information.h"
#include "settings/sections/settings_main.h"
#include "settings/sections/settings_premium.h"
#include "settings/sections/settings_shortcuts.h"
#include "settings/settings_search.h"
#include "settings/settings_sidebar.h"
#include "ui/boxes/peer_qr_box.h"
#include "ui/effects/ripple_animation.h" // MaskByDrawer.
#include "ui/widgets/menu/menu_add_action_callback.h"
#include "ui/widgets/menu/menu_add_action_callback_factory.h"
#include "ui/widgets/menu/menu_item_base.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/discrete_sliders.h"
#include "ui/widgets/popup_menu.h"
#include "ui/wrap/fade_wrap.h"
#include "ui/ui_utility.h"
#include "window/window_session_controller.h"
#include "window/window_slide_animation.h"

#include "styles/style_chat.h" // popupMenuExpandedSeparator
#include "styles/style_info.h"
#include "styles/style_layers.h"
#include "styles/style_settings.h"

namespace Info {
namespace {

const style::InfoTopBar &TopBarStyle(Wrap wrap) {
	return (wrap == Wrap::Layer)
		? st::infoLayerTopBar
		: st::infoTopBar;
}

[[nodiscard]] bool HasCustomTopBar(not_null<const Controller*> controller) {
	const auto section = controller->section();
	return (section.type() == Section::Type::BotStarRef)
		|| (section.type() == Section::Type::Profile)
		|| (section.type() == Section::Type::Community)
		|| ((section.type() == Section::Type::Settings)
			&& section.settingsType()->hasCustomTopBar())
		|| (section.type() == Section::Type::Stories
			&& controller->key().storiesAlbumId() != Stories::ArchiveId()
			&& controller->key().storiesPeer()
			&& controller->key().storiesPeer()->isSelf());
}

[[nodiscard]] bool CloseWindowRootedAt(
		not_null<Window::SessionController*> controller,
		not_null<Data::Thread*> thread) {
	if (controller->windowId().thread != thread) {
		return false;
	}
	Core::App().closeWindow(&controller->window());
	return true;
}

[[nodiscard]] bool NativeProfile(not_null<ContentMemento*> memento) {
	const auto profile = dynamic_cast<Profile::Memento*>(memento.get());
	return profile && profile->nativeProfile();
}

[[nodiscard]] Fn<Ui::StringWithNumbers(int)> SelectedTitleForMedia(
		Section::MediaType type) {
	return [type](int count) {
		using Type = Storage::SharedMediaType;
		return [&] {
			switch (type) {
			case Type::Photo: return tr::lng_media_selected_photo;
			case Type::GIF: return tr::lng_media_selected_gif;
			case Type::Video: return tr::lng_media_selected_video;
			case Type::File: return tr::lng_media_selected_file;
			case Type::MusicFile: return tr::lng_media_selected_song;
			case Type::Link: return tr::lng_media_selected_link;
			case Type::RoundVoiceFile: return tr::lng_media_selected_audio;
			case Type::PhotoVideo: return tr::lng_stories_row_count;
			case Type::Poll: return tr::lng_media_selected_poll;
			}
			Unexpected("Type in TopBar::generateSelectedText()");
		}()(tr::now, lt_count, count, Ui::StringWithNumbers::FromString);
	};
}

} // namespace

SelectedItems::SelectedItems(Section::MediaType mediaType)
: title(SelectedTitleForMedia(mediaType)) {
}

WrapWidget::WrapWidget(
	QWidget *parent,
	not_null<Window::SessionController*> window,
	Wrap wrap,
	not_null<Memento*> memento,
	WideSettings *sidebarFor)
: SectionWidget(parent, window, rpl::producer<PeerData*>())
, _sidebarFor(sidebarFor)
, _isSeparatedWindow(
	window->windowId().type == Window::SeparateType::SharedMedia)
, _wrap(wrap)
, _controller(createController(window, memento->content()))
, _topShadow(this)
, _bottomShadow(this) {
	_topShadow->toggleOn(
		topShadowToggledValue(
		) | rpl::filter([](bool shown) {
			return true;
		}));

	_bottomShadow->toggleOn(
		_desiredBottomShadowVisibilities.events(
		) | rpl::flatten_latest() | rpl::distinct_until_changed());

	_wrap.changes(
	) | rpl::on_next([this] {
		setupTop();
		finishShowContent();
	}, lifetime());
	selectedListValue(
	) | rpl::on_next([this](SelectedItems &&items) {
		InvokeQueued(this, [this, items = std::move(items)]() mutable {
			if (_topBar) {
				_topBar->setSelectedItems(std::move(items));
			}
		});
	}, lifetime());
	if (_sidebarFor) {
		_sidebarSearch = Ui::CreateChild<::Settings::SidebarSearch>(
			this,
			[=] { _controller->showSettings(::Settings::Search::Id()); },
			[=] { _controller->showBackFromStack(); });
		_topBarMenuToggle.reset(_sidebarSearch->menu());
		_topBarMenuToggle->setAccessibleName(
			tr::lng_sr_profile_menu(tr::now));
		_topBarMenuToggle->addClickHandler([=] { showTopBarMenu(); });
	}
	restoreHistoryStack(memento->takeStack());
	subscribeToThreadDestroyed();
}

void WrapWidget::subscribeToThreadDestroyed() {
	_threadDestroyedLifetime.destroy();
	_mementoThreadLifetimes.clear();
	if (const auto topic = _controller->topic()) {
		_mementoThreadLifetimes.push_back(Memento::WatchThread(
			topic,
			topic->destroyed()));
		topic->destroyed(
		) | rpl::on_next([=] {
			if (_wrap.current() == Wrap::Layer) {
				_controller->parentController()->hideSpecialLayer();
			} else if (_wrap.current() == Wrap::Narrow) {
				const auto parent = _controller->parentController();
				if (CloseWindowRootedAt(parent, topic)) {
					return;
				} else if (!parent->windowId().hasChatsList()) {
					showHistoryAfterThreadDestroyed(topic->history());
					return;
				}
				parent->showBackFromStack(
					Window::SectionShow(
						anim::type::normal,
						anim::activation::background));
			} else {
				_removeRequests.fire({});
			}
		}, _threadDestroyedLifetime);
	} else if (const auto sublist = _controller->sublist()) {
		_mementoThreadLifetimes.push_back(Memento::WatchThread(
			sublist,
			sublist->destroyed()));
		sublist->destroyed(
		) | rpl::on_next([=] {
			const auto parent = _controller->parentController();
			if (CloseWindowRootedAt(parent, sublist)) {
				return;
			} else if (_wrap.current() == Wrap::Narrow
				&& !parent->windowId().hasChatsList()) {
				showHistoryAfterThreadDestroyed(sublist->owningHistory());
				return;
			}
			auto keep = base::take(_threadDestroyedLifetime);
			auto removeRequests = base::take(_removeRequests);
			parent->hideSpecialLayer();
			parent->showBackFromStack(
				Window::SectionShow(
					anim::type::instant,
					anim::activation::background));
			parent->clearSectionStack(Window::SectionShow(
				Window::SectionShow::Way::ClearStack,
				anim::type::instant));
			removeRequests.fire({});
		}, _threadDestroyedLifetime);
	}
	subscribeToStackThreadsDestroyed();
}

void WrapWidget::subscribeToStackThreadsDestroyed() {
	auto topics = base::flat_set<not_null<Data::ForumTopic*>>();
	auto sublists = base::flat_set<not_null<Data::SavedSublist*>>();
	for (const auto &item : _historyStack) {
		if (const auto topic = item.section->topic()) {
			topics.emplace(topic);
		} else if (const auto sublist = item.section->sublist()) {
			sublists.emplace(sublist);
		}
	}
	const auto remove = [=](not_null<Data::Thread*> thread) {
		removeThreadFromStack(thread);
	};
	for (const auto &topic : topics) {
		_mementoThreadLifetimes.push_back(Memento::WatchThread(
			topic,
			topic->destroyed(),
			remove));
	}
	for (const auto &sublist : sublists) {
		_mementoThreadLifetimes.push_back(Memento::WatchThread(
			sublist,
			sublist->destroyed(),
			remove));
	}
}

void WrapWidget::removeThreadFromStack(not_null<Data::Thread*> thread) {
	const auto was = _historyStack.size();
	for (auto i = begin(_historyStack); i != end(_historyStack);) {
		const auto content = i->section.get();
		if ((content->topic() == thread) || (content->sublist() == thread)) {
			i = _historyStack.erase(i);
		} else {
			++i;
		}
	}
	if (_historyStack.size() != was && !hasStackHistory() && _content) {
		setupTop();
		finishShowContent();
	}
}

void WrapWidget::setupShortcuts() {
	if (_sidebarFor || _shortcutsSetup) {
		return;
	}
	_shortcutsSetup = true;
	const auto boxShown = lifetime().make_state<rpl::variable<bool>>(
		_controller->parentController()->boxShownValue());
	const auto isSettings = [=] {
		return _controller->section().type() == Section::Type::Settings;
	};
	const auto isContentSearch = [=] {
		return _content && _content->searchAvailable();
	};
	const auto isSearchSettings = [=] {
		return isSettings()
			&& (_controller->section().settingsType()
				== ::Settings::Search::Id());
	};

	Shortcuts::Requests(
	) | rpl::filter([=] {
		return (Core::App().activeWindow()
				== &_controller->parentController()->window())
			&& (requireTopBarSearch()
				|| (isSettings() && !boxShown->current())
				|| isContentSearch());
	}) | rpl::on_next([=](not_null<Shortcuts::Request*> request) {
		using Command = Shortcuts::Command;
		request->check(Command::Search) && request->handle([=] {
			if (requireTopBarSearch()) {
				_topBar->showSearch();
			} else if (_settingsSidebar && isSettings()) {
				_settingsSidebar->controller()->showSettings(
					::Settings::Search::Id());
			} else if (isSearchSettings()) {
				_content->setInnerFocus();
			} else if (isSettings()) {
				_controller->showSettings(::Settings::Search::Id());
			} else if (isContentSearch()) {
				_content->showSearch();
			}
			return true;
		});
	}, lifetime());
}

void WrapWidget::restoreHistoryStack(
		std::vector<std::shared_ptr<ContentMemento>> stack) {
	Expects(!stack.empty());
	Expects(!hasStackHistory());

	auto content = std::move(stack.back());
	stack.pop_back();
	if (!stack.empty()) {
		_historyStack.reserve(stack.size());
		for (auto &stackItem : stack) {
			auto item = StackItem();
			item.section = std::move(stackItem);
			_historyStack.push_back(std::move(item));
		}
	}

	startInjectingActivePeerProfiles();

	showNewContent(content.get());
}

void WrapWidget::startInjectingActivePeerProfiles() {
	using namespace rpl::mappers;
	rpl::combine(
		_wrap.value(),
		_controller->parentController()->activeChatValue()
	) | rpl::filter(
		(_1 == Wrap::Side) && _2
	) | rpl::map(
		_2
	) | rpl::on_next([this](Dialogs::Key key) {
		injectActiveProfile(key);
	}, lifetime());

}

void WrapWidget::injectActiveProfile(Dialogs::Key key) {
	if (const auto peer = key.peer()) {
		injectActivePeerProfile(peer);
	}
}

void WrapWidget::injectActivePeerProfile(not_null<PeerData*> peer) {
	const auto firstPeer = hasStackHistory()
		? _historyStack.front().section->peer()
		: _controller->peer();
	const auto firstSectionType = hasStackHistory()
		? _historyStack.front().section->section().type()
		: _controller->section().type();
	const auto firstSectionMediaType = [&] {
		if (firstSectionType != Section::Type::Media
			&& firstSectionType != Section::Type::GlobalMedia) {
			return Section::MediaType::kCount;
		}
		return hasStackHistory()
			? _historyStack.front().section->section().mediaType()
			: _controller->section().mediaType();
	}();
	const auto firstSavedMessages = hasStackHistory()
		? _historyStack.front().section->savedMessages()
		: _controller->key().savedMessages();
	auto expected = Memento::Default(peer);
	const auto expectedContent = expected->content();
	const auto expectedSection = expectedContent->section();
	const auto expectedMediaType = (expectedSection.type()
		== Section::Type::Media)
		? expectedSection.mediaType()
		: Section::MediaType::kCount;
	if (firstSectionType != expectedSection.type()
		|| firstSectionMediaType != expectedMediaType
		|| firstSavedMessages != expectedContent->savedMessages()
		|| firstPeer != peer) {
		injectActiveProfileMemento(expected->takeStack().front());
	}
}

void WrapWidget::injectActiveProfileMemento(
		std::shared_ptr<ContentMemento> memento) {
	auto injected = StackItem();
	injected.section = std::move(memento);
	_historyStack.insert(
		_historyStack.begin(),
		std::move(injected));
	if (_content) {
		setupTop();
		finishShowContent();
	}
}

std::unique_ptr<Controller> WrapWidget::createController(
		not_null<Window::SessionController*> window,
		not_null<ContentMemento*> memento) {
	auto result = std::make_unique<Controller>(
		this,
		window,
		memento);
	return result;
}

Key WrapWidget::key() const {
	return _controller->key();
}

Dialogs::RowDescriptor WrapWidget::activeChat() const {
	if (const auto peer = key().peer()) {
		return Dialogs::RowDescriptor(
			peer->owner().history(peer),
			FullMsgId());
	} else if (const auto storiesPeer = key().storiesPeer()) {
		return (key().storiesAlbumId() == Stories::ArchiveId())
			? Dialogs::RowDescriptor()
			: Dialogs::RowDescriptor(
				storiesPeer->owner().history(storiesPeer),
				FullMsgId());
	} else if (const auto giftsPeer = key().giftsPeer()) {
		return Dialogs::RowDescriptor(
			giftsPeer->owner().history(giftsPeer),
			FullMsgId());
	} else if (const auto musicPeer = key().musicPeer()) {
		return Dialogs::RowDescriptor(
			musicPeer->owner().history(musicPeer),
			FullMsgId());
	} else if (key().settingsSelf()
			|| key().isDownloads()
			|| key().reactionsContextId()
			|| key().poll()
			|| key().starrefPeer()
			|| key().statisticsTag().peer) {
		return Dialogs::RowDescriptor();
	}
	Unexpected("Owner in WrapWidget::activeChat().");
}

void WrapWidget::forceContentRepaint() {
	// WA_OpaquePaintEvent on TopBar creates render glitches when
	// animating the LayerWidget's height :( Fixing by repainting.
	if (_topBar) {
		_topBar->update();
	}
	_content->update();
}

void WrapWidget::refreshContent(not_null<ContentWidget*> expected) {
	if (_mementoTaken || (_content.data() != expected)) {
		return;
	}
	const auto memento = _content->createMemento();
	memento->setInPlaceRefresh(true);
	showNewContent(memento.get());
}

void WrapWidget::setupTop() {
	if (_sidebarSearch
		|| HasCustomTopBar(_controller.get())
		|| wrap() == Wrap::Search
		|| wrap() == Wrap::StoryAlbumEdit) {
		_topBar.destroy();
		setupShortcuts();
		return;
	}
	createTopBar();
}

void WrapWidget::createTopBar() {
	const auto wrapValue = wrap();
	auto selectedItems = _topBar
		? _topBar->takeSelectedItems()
		: SelectedItems(Section::MediaType::kCount);
	_topBar.create(
		this,
		_controller.get(),
		TopBarStyle(wrapValue),
		std::move(selectedItems));
	_topBar->selectionActionRequests(
	) | rpl::on_next([=](SelectionAction action) {
		_content->selectionAction(action);
	}, _topBar->lifetime());

	if (hasBackButton()) {
		_topBar->enableBackButton();
		_topBar->backRequest(
		) | rpl::on_next([=] {
			checkBeforeClose([=] { _controller->showBackFromStack(); });
		}, _topBar->lifetime());
	} else if (wrapValue == Wrap::Side) {
		auto close = _topBar->addButton(
			base::make_unique_q<Ui::IconButton>(
				_topBar,
				st::infoTopBarClose));
		close->setAccessibleName(tr::lng_sr_close_panel(tr::now));
		close->addClickHandler([this] {
			_controller->parentController()->closeThirdSection();
		});
	}
	_topBar->storyClicks() | rpl::on_next([=] {
		if (const auto peer = _controller->key().peer()) {
			_controller->parentController()->openPeerStories(peer->id);
		}
	}, _topBar->lifetime());
	if (wrapValue == Wrap::Layer && !_sidebarFor) {
		auto close = _topBar->addButton(
			base::make_unique_q<Ui::IconButton>(
				_topBar,
				st::infoLayerTopBarClose));
		close->setAccessibleName(tr::lng_sr_close_panel(tr::now));
		close->addClickHandler([this] {
			checkBeforeClose([=] {
				_controller->parentController()->hideSpecialLayer();
			});
		});
	} else if (requireTopBarSearch()) {
		auto search = _controller->searchFieldController();
		Assert(search != nullptr);
		setupShortcuts();
		_topBar->createSearchView(
			search,
			_controller->searchEnabledByContent(),
			_controller->takeSearchStartsFocused());
	}
	_topBar->lower();
	_topBar->resizeToWidth(width());
	_topBar->finishAnimating();
	_topBar->show();
}

void WrapWidget::setupTopBarMenuToggle() {
	Expects(_content != nullptr);

	if (!_topBar) {
		return;
	}
	const auto key = _controller->key();
	const auto section = _controller->section();
	if (section.type() == Section::Type::Profile
		&& (wrap() != Wrap::Side || hasStackHistory())) {
		addTopBarMenuButton();
		addProfileCallsButton();
	} else if (section.type() == Section::Type::Settings) {
		addTopBarMenuButton();
		if (section.settingsType() == ::Settings::MainId()) {
			const auto &st = (wrap() == Wrap::Layer)
				? st::infoLayerTopBarSearch
				: st::infoTopBarSearch;
			const auto button = _topBar->addButton(
				base::make_unique_q<Ui::IconButton>(_topBar, st));
			button->setAccessibleName(tr::lng_dlg_filter(tr::now));
			button->addClickHandler([=] {
				_controller->showSettings(::Settings::Search::Id());
			});
		} else if (section.settingsType() == ::Settings::ShortcutsId()) {
			const auto &st = (wrap() == Wrap::Layer)
				? st::infoLayerTopBarKeysLegend
				: st::infoTopBarKeysLegend;
			const auto button = _topBar->addButton(
				base::make_unique_q<Ui::IconButton>(_topBar, st));
			button->setAccessibleName(tr::lng_keys_legend_title(tr::now));
			button->addClickHandler([=] {
				ShowKeysLegend(&_controller->parentController()->window());
			});
		} else if (section.settingsType() == ::Settings::InformationId()) {
			const auto controller = _controller->parentController();
			const auto self = controller->session().user();
			const auto show = controller->uiShow();
			const auto &st = (wrap() == Wrap::Layer)
				? st::infoLayerTopBarQr
				: st::infoTopBarQr;
			const auto button = _topBar->addButton(
				base::make_unique_q<Ui::IconButton>(_topBar, st));
			button->setAccessibleName(tr::lng_group_invite_context_qr(tr::now));
			button->addClickHandler([show, self] {
				Ui::DefaultShowFillPeerQrBoxCallback(show, self);
			});
		} else if (section.settingsType() == ::Settings::GiftMarketId()) {
			_topBar->addButton(::Settings::CreateGiftMarketBalance(
				_topBar.data(),
				_controller.get(),
				TopBarStyle(wrap()).height));
		}
		setupShortcuts();
	} else if (section.type() == Section::Type::Media) {
		addTopBarMenuButton();
	} else if (section.type() == Section::Type::Downloads) {
		auto &manager = Core::App().downloadManager();
		rpl::merge(
			rpl::single(false),
			manager.loadingListChanges() | rpl::map_to(false),
			manager.loadedAdded() | rpl::map_to(true),
			manager.loadedRemoved() | rpl::map_to(false)
		) | rpl::on_next([=, &manager](bool definitelyHas) {
			const auto has = [&] {
				for ([[maybe_unused]] const auto id : manager.loadingList()) {
					return true;
				}
				for ([[maybe_unused]] const auto id : manager.loadedList()) {
					return true;
				}
				return false;
			};
			if (!definitelyHas && !has()) {
				_topBarMenuToggle = nullptr;
			} else if (!_topBarMenuToggle) {
				addTopBarMenuButton();
			}
		}, _topBar->lifetime());
	} else if (key.giftsPeer()) {
		addTopBarMenuButton();
	} else if (section.type() == Section::Type::Statistics) {
		_content->topBarMenuFilledChanges(
		) | rpl::on_next([=] {
			if (!_topBarMenuToggle) {
				addTopBarMenuButton();
			}
		}, _topBar->lifetime());
	}
}

void WrapWidget::checkBeforeClose(Fn<void()> close) {
	_content->checkBeforeClose(crl::guard(this, [=] {
		_controller->parentController()->hideLayer();
		close();
	}));
}

void WrapWidget::checkBeforeCloseByEscape(Fn<void()> close) {
	if (_topBar) {
		_topBar->checkBeforeCloseByEscape([&] {
			_content->checkBeforeCloseByEscape(crl::guard(this, [=] {
				WrapWidget::checkBeforeClose(close);
			}));
		});
	} else {
		_content->checkBeforeCloseByEscape(crl::guard(this, [=] {
			WrapWidget::checkBeforeClose(close);
		}));
	}
}

void WrapWidget::addTopBarMenuButton() {
	Expects(_topBar != nullptr);
	Expects(_content != nullptr);

	if (!topBarMenuHasActions()) {
		return;
	}

	_topBarMenuToggle.reset(_topBar->addButton(
		base::make_unique_q<Ui::IconButton>(
			_topBar,
			(wrap() == Wrap::Layer
				? st::infoLayerTopBarMenu
				: st::infoTopBarMenu))));
	_topBarMenuToggle->setAccessibleName(tr::lng_sr_profile_menu(tr::now));
	_topBarMenuToggle->addClickHandler([this] {
		showTopBarMenu();
	});

	Shortcuts::Requests(
	) | rpl::filter([=] {
		return (_controller->section().type() == Section::Type::Profile);
	}) | rpl::on_next([=](not_null<Shortcuts::Request*> request) {
		using Command = Shortcuts::Command;

		request->check(Command::ShowChatMenu, 1) && request->handle([=] {
			Window::ActivateWindow(_controller->parentController());
			showTopBarMenu();
			return true;
		});
	}, _topBarMenuToggle->lifetime());
}

bool WrapWidget::closeByOutsideClick() const {
	return _content->closeByOutsideClick();
}

void WrapWidget::addProfileCallsButton() {
	Expects(_topBar != nullptr);

	const auto peer = key().peer();
	const auto user = peer ? peer->asUser() : nullptr;
	if (!user || user->sharedMediaInfo() || user->isInaccessible()) {
		return;
	}

	user->session().changes().peerFlagsValue(
		user,
		Data::PeerUpdate::Flag::HasCalls
	) | rpl::filter([=] {
		return user->hasCalls();
	}) | rpl::take(
		1
	) | rpl::on_next([=] {
		_topBar->addButton(
			base::make_unique_q<Ui::IconButton>(
				_topBar,
				(wrap() == Wrap::Layer
					? st::infoLayerTopBarCall
					: st::infoTopBarCall))
		)->addClickHandler([=] {
			Core::App().calls().startOutgoingCall(user, {});
		});
	}, _topBar->lifetime());

	if (user && user->callsStatus() == UserData::CallsStatus::Unknown) {
		user->updateFull();
	}
}

bool WrapWidget::topBarMenuHasActions() const {
	const auto menu = base::make_unique_q<Ui::PopupMenu>(
		QWidget::window(),
		st::popupMenuExpandedSeparator);
	_content->fillTopBarMenu(Ui::Menu::CreateAddActionCallback(menu));
	return !menu->empty();
}

void WrapWidget::showTopBarMenu() {
	if (_topBarMenu) {
		_topBarMenu->hideMenu(true);
		return;
	}
	_topBarMenu = base::make_unique_q<Ui::PopupMenu>(
		QWidget::window(),
		st::popupMenuExpandedSeparator);

	_topBarMenu->setDestroyedCallback([this] {
		InvokeQueued(this, [this] { _topBarMenu = nullptr; });
		if (auto toggle = _topBarMenuToggle.get()) {
			toggle->setForceRippled(false);
		}
	});

	_content->fillTopBarMenu(Ui::Menu::CreateAddActionCallback(_topBarMenu));
	if (_topBarMenu->empty()) {
		_topBarMenu = nullptr;
		return;
	}
	_topBarMenu->setForcedOrigin(Ui::PanelAnimation::Origin::TopRight);
	_topBarMenuToggle->setForceRippled(true);
	auto position = st::infoLayerTopBarMenuPosition;
	if (_sidebarSearch) {
		const auto &st = st::settingsSidebarMenu;
		const auto size = st.rippleAreaSize;
		position = st.rippleAreaPosition + QPoint(size, size);
	}
	const auto anchor = Ui::PopupMenu::ConstrainToParentScreen(
		_topBarMenu,
		_topBarMenuToggle->mapToGlobal(position));
	if (_sidebarSearch && _topBarMenu->prepareGeometryFor(anchor)) {
		const auto padding = _topBarMenu->preparedPadding();
		const auto offset = QPoint(padding.right(), padding.top());
		_topBarMenu->move(_topBarMenu->pos() + offset);
		_topBarMenu->popupPrepared();
	} else {
		_topBarMenu->popup(anchor);
	}
}

bool WrapWidget::requireTopBarSearch() const {
	if (!_topBar
		|| !_controller->searchFieldController()
		|| (_controller->wrap() == Wrap::Layer)
		|| (_controller->section().type() == Section::Type::Profile)
		|| key().isDownloads()) {
		return false;
	} else if (hasStackHistory()
		|| _controller->section().type() == Section::Type::RequestsList) {
		return true;
	}
	return false;
}

bool WrapWidget::showBackFromStackInternal(
		const Window::SectionShow &params) {
	if (hasStackHistory()) {
		auto last = std::move(_historyStack.back());
		_historyStack.pop_back();
		showNewContent(
			last.section.get(),
			params.withWay(Window::SectionShow::Way::Backward));
		return true;
	}
	return (wrap() == Wrap::Layer);
}

void WrapWidget::removeFromStack(const std::vector<Section> &sections) {
	for (const auto &section : sections) {
		const auto it = ranges::find_if(_historyStack, [&](
				const StackItem &item) {
			const auto &s = item.section->section();
			if (s.type() != section.type()) {
				return false;
			} else if (s.type() == Section::Type::SavedSublists) {
				return true;
			} else if (s.type() == Section::Type::Media) {
				return (s.mediaType() == section.mediaType());
			} else if (s.type() == Section::Type::Settings) {
				return (s.settingsType() == section.settingsType());
			}
			return false;
		});
		if (it != end(_historyStack)) {
			_historyStack.erase(it);
		}
	}
}

void WrapWidget::showContent(object_ptr<ContentWidget> content) {
	if (auto old = std::exchange(_content, std::move(content))) {
		if (Ui::InFocusChain(old)) {
			// Prevent activating dialogs filter field while animating.
			setFocus();
		}
		old->hide();

		// Content destructor may invoke closeBox() that will try to
		// start layer animation. If we won't detach old content from
		// its parent WrapWidget layer animation will be started with a
		// partially destructed grand-child widget and result in a crash.
		old->setParent(nullptr);
		old.destroy();
	}
	_additionalScroll = 0;
	_content->applyMaxVisibleHeight(_maxVisibleHeight);
	_content->show();
	finishShowContent();

	_content->scrollBottomSkipValue(
	) | rpl::on_next([=] { updateContentGeometry(); }, _content->lifetime());
}

void WrapWidget::finishShowContent() {
	setupTopBarMenuToggle();
	updateContentGeometry();
	_content->setIsStackBottom(!hasStackHistory());
	if (_sidebarSearch) {
		const auto type = _controller->section().settingsType();
		_sidebarSearch->setSearching(type == ::Settings::Search::Id());
	} else if (_topBar) {
		_topBar->setTitle({
			.title = _content->title(),
			.subtitle = _content->subtitle(),
			.badge = _content->titleBadge(),
		});
		_topBar->setStories(_content->titleStories());
	}
	_desiredHeights.fire(desiredHeightForContent());
	_desiredShadowVisibilities.fire(_content->desiredShadowVisibility());
	_desiredBottomShadowVisibilities.fire(
		_content->desiredBottomShadowVisibility());
	if (auto selection = _content->selectedListValue()) {
		_selectedLists.fire(std::move(selection));
	} else {
		_selectedLists.fire(rpl::single(
			SelectedItems(Storage::SharedMediaType::Photo)));
	}
	_scrollTillBottomChanges.fire(_content->scrollTillBottomChanges());
	_topShadow->raise();
	_topShadow->finishAnimating();
	_bottomShadow->raise();
	_bottomShadow->finishAnimating();
	_contentChanges.fire({});
}

rpl::producer<bool> WrapWidget::topShadowToggledValue() const {
	return _desiredShadowVisibilities.events()
		| rpl::flatten_latest(
		) | rpl::map([=](bool v) { return v && (_topBar != nullptr); });
}

rpl::producer<int> WrapWidget::desiredHeightForContent() const {
	using namespace rpl::mappers;
	return rpl::single(0) | rpl::then(rpl::combine(
		_content->desiredHeightValue(),
		(_topBar ? _topBar->heightValue() : rpl::single(0)),
		_1 + _2));
}

rpl::producer<SelectedItems> WrapWidget::selectedListValue() const {
	auto current = _content
		? _content->selectedListValue()
		: nullptr;
	return _selectedLists.events_starting_with(current
		? std::move(current)
		: rpl::single(SelectedItems(Storage::SharedMediaType::Photo))
	) | rpl::flatten_latest();
}

object_ptr<ContentWidget> WrapWidget::createContent(
		not_null<ContentMemento*> memento,
		not_null<Controller*> controller) {
	return memento->createWidget(
		this,
		controller,
		contentGeometry());
}

rpl::producer<Wrap> WrapWidget::wrapValue() const {
	return _wrap.value();
}

void WrapWidget::setWrap(Wrap wrap) {
	_wrap = wrap;
}

rpl::producer<bool> WrapWidget::contentTillBottomValue() const {
	return _contentTillBottom.value();
}

rpl::producer<> WrapWidget::contentChanged() const {
	return _contentChanges.events();
}

bool WrapWidget::hasTopBarShadow() const {
	return _topShadow->toggled();
}

QPixmap WrapWidget::grabForShowAnimation(
		const Window::SectionSlideParams &params) {
	if (params.withTopBarShadow) {
		_topShadow->setVisible(false);
	} else {
		_topShadow->setVisible(_topShadow->toggled());
	}
	const auto expanding = _expanding;
	if (expanding) {
		_grabbingForExpanding = true;
	}
	auto result = Ui::GrabWidget(this);
	if (expanding) {
		_grabbingForExpanding = false;
	}
	if (params.withTopBarShadow) {
		_topShadow->setVisible(true);
	}
	return result;
}

void WrapWidget::showAnimatedHook(
		const Window::SectionSlideParams &params) {
	if (params.withTopBarShadow) {
		_topShadow->setVisible(true);
	}
	_topBarSurrogate = createTopBarSurrogate(this);
}

void WrapWidget::doSetInnerFocus() {
	if (!_topBar || !_topBar->focusSearchField()) {
		_content->setInnerFocus();
	}
}

void WrapWidget::showFinishedHook() {
	// Restore shadow visibility after showChildren() call.
	_topShadow->toggle(_topShadow->toggled(), anim::type::instant);
	_bottomShadow->toggle(_bottomShadow->toggled(), anim::type::instant);
	_topBarSurrogate.destroy();
	_content->showFinished();

	if (_topBarMenuToggle
		&& _controller->section().type() == Section::Type::Settings) {
		const auto controller = _controller->parentController();
		const auto settingsType = _controller->section().settingsType();
		const auto highlightId = [&]() -> QString {
			if (settingsType == ::Settings::MainId()) {
				return u"settings/log-out"_q;
			} else if (settingsType == ::Settings::ChatId()) {
				return u"chat/themes-create"_q;
			}
			return QString();
		}();
		if (!highlightId.isEmpty()
			&& controller->takeHighlightControlId(highlightId)) {
			showTopBarMenu();
			if (_topBarMenu) {
				const auto menu = _topBarMenu->menu();
				for (const auto &action : menu->items()) {
					const auto controlId = "highlight-control-id";
					if (action->property(controlId).toString() == highlightId) {
						::Settings::HighlightWidget(action.get());
						break;
					}
				}
			}
		}
	}
}

bool WrapWidget::showInternal(
		not_null<Window::SectionMemento*> memento,
		const Window::SectionShow &params) {
	if (auto infoMemento = dynamic_cast<Memento*>(memento.get())) {
		if (_mementoTaken || infoMemento->stackSize() > 1) {
			return false;
		}
		if (_sidebarFor) {
			return _sidebarFor->navigate(infoMemento, params);
		}
		auto content = infoMemento->content();
		auto skipInternal = hasStackHistory()
			&& (params.way == Window::SectionShow::Way::ClearStack);
		if (_controller->validateMementoPeer(content)) {
			if (!skipInternal && _content->showInternal(content)) {
				return true;
			}
		}

		// If we're in a nested section and we're asked to show
		// a chat profile that is at the bottom of the stack we'll
		// just go back in the stack all the way instead of pushing.
		if (returnToFirstStackFrame(content, params)) {
			return true;
		}

		showNewContent(content, params);
		return true;
	}
	return false;
}

std::shared_ptr<Window::SectionMemento> WrapWidget::createMemento() {
	auto stack = std::vector<std::shared_ptr<ContentMemento>>();
	stack.reserve(_historyStack.size() + 1);
	for (auto &stackItem : base::take(_historyStack)) {
		stack.push_back(std::move(stackItem.section));
	}
	stack.push_back(_content->createMemento());

	// We're not in valid state anymore and supposed to be destroyed. The
	// controller used to be destroyed right here, but the content widgets
	// hold it by a raw pointer and outlive this call - MainWidget::showHistory
	// takes the memento, shows the history and only then destroys the section.
	// It is destroyed with us instead, after _content, which is declared
	// after it.
	_mementoTaken = true;

	return std::make_shared<Memento>(
		std::move(stack),
		base::take(_mementoThreadLifetimes));
}

SendMenu::Details WrapWidget::sendMenuDetails() const {
	return _content ? _content->sendMenuDetails() : SendMenu::Details();
}

bool WrapWidget::processChosenSticker(ChatHelpers::FileChosen &&chosen) {
	return _content
		? _content->processChosenSticker(std::move(chosen))
		: false;
}

rpl::producer<int> WrapWidget::desiredHeightValue() const {
	return _desiredHeights.events_starting_with(desiredHeightForContent())
		| rpl::flatten_latest();
}

QRect WrapWidget::contentGeometry() const {
	const auto top = _sidebarSearch
		? st::infoLayerTopBarHeight
		: _topBar ? _topBar->height() : 0;
	const auto search = _sidebarSearch
		&& _controller->section().settingsType() == ::Settings::Search::Id();
	const auto skip = search ? st::settingsSidebarVertical : 0;
	const auto bottom = search ? st::settingsSidebarInset : 0;
	return rect().marginsRemoved(
		{ 0, std::min(top + skip, height()), 0, bottom });
}

bool WrapWidget::returnToFirstStackFrame(
		not_null<ContentMemento*> memento,
		const Window::SectionShow &params) {
	if (!hasStackHistory()) {
		return false;
	}
	const auto first = _historyStack.front().section.get();
	if (first->peer() == memento->peer()
		&& first->savedMessages() == memento->savedMessages()
		&& first->topic() == memento->topic()
		&& first->sublist() == memento->sublist()
		&& first->section().type() == memento->section().type()
		&& first->section().type() == Section::Type::Profile
		&& NativeProfile(first) == NativeProfile(memento)) {
		_historyStack.resize(1);
		_controller->showBackFromStack();
		return true;
	}
	return false;
}

void WrapWidget::showNewContent(
		not_null<ContentMemento*> memento,
		const Window::SectionShow &params) {
	const auto saveToStack = (_content != nullptr)
		&& (params.way == Window::SectionShow::Way::Forward);
	if (_sidebarSearch && _content) {
		_sidebarSearch->saveList();
	}
	const auto needAnimation = (_content != nullptr)
		&& !_sidebarSearch
		&& (params.animated != anim::type::instant);
	auto animationParams = SectionSlideParams();
	auto newController = createController(
		_controller->parentController(),
		memento);
	if (newController) {
		newController->takeStepData(_controller.get());
	}
	auto newContent = object_ptr<ContentWidget>(nullptr);
	const auto withBackButton = willHaveBackButton(params);
	const auto createInAdvance = needAnimation || withBackButton;
	if (createInAdvance) {
		newContent = createContent(memento, newController.get());
	}
	if (needAnimation) {
		animationParams.withTopBarShadow = hasTopBarShadow()
			&& newContent->hasTopBarShadow();
		animationParams.oldContentCache = grabForShowAnimation(
			animationParams);
		const auto layer = (wrap() == Wrap::Layer);
		animationParams.withFade = layer;
		animationParams.topSkip = layer ? st::boxRadius : 0;

		if (HasCustomTopBar(_controller.get())
			|| HasCustomTopBar(newController.get())) {
			const auto s = QSize(
				newContent->width(),
				animationParams.topSkip);
			auto image = Ui::RippleAnimation::MaskByDrawer(s, false, [&](
					QPainter &p) {
				const auto r = QRect(0, 0, s.width(), s.height() * 2);
				p.drawRoundedRect(r, st::boxRadius, st::boxRadius);
			});
			animationParams.topMask = Ui::PixmapFromImage(std::move(image));
		}
	}
	if (saveToStack) {
		auto item = StackItem();
		item.section = _content->createMemento();
		_historyStack.push_back(std::move(item));
	} else if (params.way == Window::SectionShow::Way::ClearStack) {
		_historyStack.clear();
	}

	if (withBackButton) {
		newContent->enableBackButton();
	}

	{
		// Let old controller outlive old content widget.
		const auto oldController = std::exchange(
			_controller,
			std::move(newController));
		if (newContent) {
			setupTop();
			showContent(std::move(newContent));
		} else {
			showNewContent(memento);
		}
	}
	subscribeToThreadDestroyed();

	if (_sidebarSearch && params.animated != anim::type::instant) {
		showFast();
	} else if (animationParams) {
		if (Ui::InFocusChain(this)) {
			setFocus();
		}
		showAnimated(
			saveToStack
				? SlideDirection::FromRight
				: SlideDirection::FromLeft,
			animationParams);
	}
}

void WrapWidget::showNewContent(not_null<ContentMemento*> memento) {
	// Validates contentGeometry().
	setupTop();
	auto newContent = createContent(memento, _controller.get());
	if (!_topBar && hasBackButton()) {
		newContent->enableBackButton();
	}
	showContent(std::move(newContent));
}

void WrapWidget::resizeEvent(QResizeEvent *e) {
	if (_topBar) {
		_topBar->resizeToWidth(width());
	}
	updateContentGeometry();
}

void WrapWidget::keyPressEvent(QKeyEvent *e) {
	if (_content
		&& (_content->processZoomKey(e) || _content->processScrollKey(e))) {
		return;
	}
	if (e->key() == Qt::Key_Escape || e->key() == Qt::Key_Back) {
		if (!closeByBackButton()) {
			checkBeforeCloseByEscape(
				[=] { _controller->showBackFromStack(); });
		}
		return;
	}
	SectionWidget::keyPressEvent(e);
}

bool WrapWidget::closeByBackButton() {
	if (_settingsSidebar && _settingsSidebar->hasStackHistory()) {
		return _settingsSidebar->showBackFromStackInternal({});
	}
	if (_sidebarFor) {
		return _sidebarFor->back();
	}
	if (!hasStackHistory() && wrap() != Wrap::Layer) {
		return false;
	}
	checkBeforeCloseByEscape(hasStackHistory()
		? Fn<void()>([=] { _controller->showBackFromStack(); })
		: Fn<void()>([=] {
			_controller->parentController()->hideSpecialLayer();
		}));
	return true;
}

void WrapWidget::updateContentGeometry() {
	if (_content) {
		if (_topBar) {
			_topShadow->resizeToWidth(width());
			_topShadow->moveToLeft(0, _topBar->height());
		}
		_content->setGeometry(contentGeometry());
		_bottomShadow->resizeToWidth(width());
		_bottomShadow->moveToLeft(
			0,
			_content->y()
				+ _content->height()
				- _content->scrollBottomSkip());
	}
}

bool WrapWidget::floatPlayerHandleWheelEvent(QEvent *e) {
	return _content->floatPlayerHandleWheelEvent(e);
}

QRect WrapWidget::floatPlayerAvailableRect() {
	return _content->floatPlayerAvailableRect();
}

object_ptr<Ui::RpWidget> WrapWidget::createTopBarSurrogate(
		QWidget *parent) {
	if (_topBar && hasBackButton()) {
		Assert(_topBar != nullptr);

		auto result = object_ptr<Ui::AbstractButton>(parent);
		result->addClickHandler([weak = base::make_weak(this)]{
			if (weak) {
				weak->_controller->showBackFromStack();
			}
		});
		result->setGeometry(_topBar->geometry());
		result->show();
		return result;
	}
	return nullptr;
}

void WrapWidget::updateGeometry(
		QRect newGeometry,
		bool expanding,
		bool contentTillBottom,
		int additionalScroll,
		int maxVisibleHeight) {
	auto scrollChanged = (_additionalScroll != additionalScroll);
	auto geometryChanged = (geometry() != newGeometry);
	auto shrinkingContent = (additionalScroll < _additionalScroll);
	_additionalScroll = additionalScroll;
	_maxVisibleHeight = maxVisibleHeight;
	_expanding = expanding;
	_contentTillBottom = contentTillBottom;

	_content->applyMaxVisibleHeight(maxVisibleHeight);

	if (geometryChanged) {
		if (shrinkingContent) {
			setGeometry(newGeometry);
		}
		if (scrollChanged) {
			_content->applyAdditionalScroll(additionalScroll);
		}
		if (!shrinkingContent) {
			setGeometry(newGeometry);
		}
	} else if (scrollChanged) {
		_content->applyAdditionalScroll(additionalScroll);
	}
}

int WrapWidget::scrollTillBottom(int forHeight) const {
	return _content->scrollTillBottom(forHeight
		- (_topBar ? _topBar->height() : 0));
}

int WrapWidget::scrollBottomSkip() const {
	return _content->scrollBottomSkip();
}

rpl::producer<int> WrapWidget::scrollTillBottomChanges() const {
	return _scrollTillBottomChanges.events_starting_with(
		_content->scrollTillBottomChanges()
	) | rpl::flatten_latest();
}

rpl::producer<bool> WrapWidget::grabbingForExpanding() const {
	return _grabbingForExpanding.value();
}

const Ui::RoundRect *WrapWidget::bottomSkipRounding() const {
	return _content->bottomSkipRounding();
}

bool WrapWidget::hasBackButton() const {
	return !_isSeparatedWindow
		&& (wrap() == Wrap::Narrow || hasStackHistory());
}

bool WrapWidget::willHaveBackButton(
		const Window::SectionShow &params) const {
	using Way = Window::SectionShow::Way;
	const auto willSaveToStack = (_content != nullptr)
		&& (params.way == Way::Forward);
	const auto willClearStack = (params.way == Way::ClearStack);
	const auto willHaveStack = !willClearStack
		&& (hasStackHistory() || willSaveToStack);
	return (wrap() == Wrap::Narrow) || willHaveStack;
}

void WrapWidget::replaceSwipeHandler(
		Ui::Controls::SwipeHandlerArgs *incompleteArgs) {
	_content->replaceSwipeHandler(std::move(incompleteArgs));
}

WrapWidget::~WrapWidget() = default;

} // namespace Info
