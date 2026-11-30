/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/history_view_subsection_tabs.h"

#include "apiwrap.h"
#include "base/qt/qt_key_modifiers.h"
#include "core/ui_integration.h"
#include "data/stickers/data_custom_emoji.h"
#include "data/data_changes.h"
#include "data/data_channel.h"
#include "data/data_forum.h"
#include "data/data_forum_topic.h"
#include "data/data_saved_messages.h"
#include "data/data_saved_sublist.h"
#include "data/data_session.h"
#include "data/data_thread.h"
#include "data/data_user.h"
#include "dialogs/dialogs_main_list.h"
#include "history/history.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "main/main_session_settings.h"
#include "mainwindow.h"
#include "ui/controls/subsection_tabs_slider.h"
#include "ui/controls/subsection_tabs_slider_reorder.h"
#include "ui/effects/ripple_animation.h"
#include "ui/text/text_utilities.h"
#include "ui/widgets/menu/menu_add_action_callback.h"
#include "ui/widgets/menu/menu_add_action_callback_factory.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/discrete_sliders.h"
#include "ui/widgets/popup_menu.h"
#include "ui/widgets/scroll_area.h"
#include "ui/widgets/scroll_math.h"
#include "ui/widgets/shadow.h"
#include "ui/dynamic_image.h"
#include "ui/dynamic_thumbnails.h"
#include "ui/screen_reader_mode.h"
#include "ui/ui_utility.h"
#include "window/window_peer_menu.h"
#include "window/window_separate_id.h"
#include "window/window_session_controller.h"

#include "styles/style_chat.h"
#include "styles/style_media_player.h" // mediaPlayerMenuCheck
#include "styles/style_menu_icons.h"

#include <QtWidgets/QApplication>

namespace HistoryView {
namespace {

constexpr auto kDefaultLimit = 12;

constexpr auto kModeShift = 0;
constexpr auto kAppearanceShift = 8;
constexpr auto kFieldMask = quint32(0xFF);

[[nodiscard]] qint32 ExtractField(qint32 stored, int shift) {
	return qint32((quint32(stored) >> shift) & kFieldMask);
}

[[nodiscard]] qint32 ReplaceField(qint32 stored, int shift, qint32 value) {
	return qint32((quint32(stored) & ~(kFieldMask << shift))
		| ((quint32(value) & kFieldMask) << shift));
}

[[nodiscard]] int SliderScrollPosition(
		not_null<Ui::ScrollArea*> scroll,
		bool vertical) {
	if (vertical) {
		return scroll->scrollTop();
	}
	return scroll->isRightToLeft()
		? (scroll->scrollLeftMax() - scroll->scrollLeft())
		: scroll->scrollLeft();
}

void ScrollSliderTo(
		not_null<Ui::ScrollArea*> scroll,
		bool vertical,
		int position) {
	if (vertical) {
		scroll->scrollToY(position);
	} else {
		scroll->scrollToX(scroll->isRightToLeft()
			? (scroll->scrollLeftMax() - position)
			: position);
	}
}

[[nodiscard]] TextWithEntities TopicTabText(
		not_null<Data::ForumTopic*> topic,
		SubsectionTabsAppearance appearance) {
	using Appearance = SubsectionTabsAppearance;
	if (appearance == Appearance::TextOnly) {
		return { st::wrap_rtl(topic->title()) };
	} else if (appearance != Appearance::IconsOnly) {
		return topic->titleWithIcon();
	} else if (topic->isGeneral()) {
		return { u"#"_q };
	} else if (const auto iconId = topic->iconId()) {
		return Data::SingleCustomEmoji(iconId);
	}
	return Ui::Text::SingleCustomEmoji(Data::TopicIconEmojiEntity({
		.title = topic->title(),
		.colorId = topic->colorId(),
	}));
}

} // namespace

SubsectionTabs::SubsectionTabs(
	not_null<Window::SessionController*> controller,
	not_null<Ui::RpWidget*> parent,
	not_null<Data::Thread*> thread)
: _controller(controller)
, _history(thread->owningHistory())
, _active(thread)
, _around(thread)
, _beforeLimit(kDefaultLimit)
, _afterLimit(kDefaultLimit) {
	track();
	refreshSlice();
	setup(parent);

	session().data().pinnedDialogsOrderUpdated() | rpl::on_next([=] {
		_refreshed.fire({});
	}, _lifetime);

	dataChanged() | rpl::on_next([=] {
		if (_loading) {
			_loading = false;
			refreshSlice();
		}
	}, _lifetime);
}

SubsectionTabs::~SubsectionTabs() {
	delete base::take(_horizontal);
	delete base::take(_vertical);
	delete base::take(_bottom);
	delete base::take(_shadow);
}

void SubsectionTabs::setup(not_null<Ui::RpWidget*> parent) {
	const auto mode = storedField(kModeShift);
	if (mode == qint32(SubsectionTabsMode::Left)) {
		setupVertical(parent);
	} else if (mode == qint32(SubsectionTabsMode::Bottom)) {
		setupHorizontal(parent, true);
	} else {
		setupHorizontal(parent, false);
	}
}

void SubsectionTabs::setupHorizontal(
		not_null<QWidget*> parent,
		bool bottom) {
	detachToggle();
	delete base::take(_vertical);
	delete base::take(bottom ? _horizontal : _bottom);
	auto &widgetRef = bottom ? _bottom : _horizontal;
	widgetRef = Ui::CreateChild<Ui::RpWidget>(parent);
	widgetRef->show();
	const auto widget = widgetRef;

	if (!_shadow) {
		_shadow = Ui::CreateChild<Ui::PlainShadow>(parent);
		_shadow->show();
	} else {
		_shadow->raise();
	}

	const auto toggle = ensureToggle(widget);
	toggle->setIconOverride(
		bottom ? &st::chatTabsToggleIconBottom : &st::chatTabsToggleIconTop,
		(bottom
			? &st::chatTabsToggleIconBottomOver
			: &st::chatTabsToggleIconTopOver));
	setToggleAccessibleState(bottom
		? SubsectionTabsMode::Bottom
		: SubsectionTabsMode::Top);
	const auto scroll = Ui::CreateChild<Ui::ScrollArea>(
		widget,
		st::chatTabsScroll,
		true);
	scroll->show();
	const auto shadow = Ui::CreateChild<Ui::PlainShadow>(widget);
	const auto slider = scroll->setOwnedWidget(
		object_ptr<Ui::HorizontalSlider>(scroll));
	_reorder = std::make_unique<Ui::SubsectionSliderReorder>(slider, scroll);
	setupSlider(scroll, slider, false);

	shadow->showOn(rpl::single(
		rpl::empty
	) | rpl::then(
		scroll->scrolls()
	) | rpl::map([=] { return scroll->scrollLeft() > 0; }));
	shadow->setAttribute(Qt::WA_TransparentForMouseEvents);

	widget->resize(
		widget->width(),
		std::max(toggle->height(), slider->height()));

	scroll->setCustomWheelProcess([=](not_null<QWheelEvent*> e) {
		const auto pixelDelta = e->pixelDelta();
		const auto angleDelta = e->angleDelta();
		if (std::abs(pixelDelta.x()) + std::abs(angleDelta.x())) {
			return false;
		}
		const auto y = pixelDelta.y() ? pixelDelta.y() : angleDelta.y();
		scroll->scrollToX(scroll->scrollLeft() - y);
		return true;
	});

	widget->sizeValue(
	) | rpl::on_next([=](QSize size) {
		const auto togglew = toggle->width();
		const auto height = size.height();
		scroll->setGeometry(togglew, 0, size.width() - togglew, height);
		shadow->setGeometry(togglew, 0, st::lineWidth, height);
	}, scroll->lifetime());

	widget->paintRequest() | rpl::on_next([=](QRect clip) {
		auto p = QPainter(widget);

		const auto line = st::lineWidth;
		p.fillRect(
			clip.intersected(
				widget->rect().marginsRemoved(
					{ 0, bottom ? line : 0, 0, bottom ? 0 : line })),
			st::windowBg);
		if (bottom) {
			const auto shadow = QRect(
				0,
				widget->height() - line,
				widget->width(),
				line);
			if (clip.intersects(shadow)) {
				p.fillRect(clip.intersected(shadow), st::shadowFg);
			}
		}
	}, widget->lifetime());

	_layoutRequests.fire({});

	startFillingSlider(scroll, slider, false);
}

void SubsectionTabs::setupVertical(not_null<QWidget*> parent) {
	detachToggle();
	delete base::take(_horizontal);
	delete base::take(_bottom);
	_vertical = Ui::CreateChild<Ui::RpWidget>(parent);
	_vertical->show();

	if (!_shadow) {
		_shadow = Ui::CreateChild<Ui::PlainShadow>(parent);
		_shadow->show();
	}

	const auto toggle = ensureToggle(_vertical);
	toggle->setIconOverride(
		&st::chatTabsToggleIconLeft,
		&st::chatTabsToggleIconLeftOver);
	setToggleAccessibleState(SubsectionTabsMode::Left);
	const auto scroll = Ui::CreateChild<Ui::ScrollArea>(
		_vertical,
		st::chatTabsScroll);
	scroll->show();
	const auto shadow = Ui::CreateChild<Ui::PlainShadow>(_vertical);
	const auto slider = scroll->setOwnedWidget(
		object_ptr<Ui::VerticalSlider>(scroll));
	_reorder = std::make_unique<Ui::SubsectionSliderReorder>(slider, scroll);
	setupSlider(scroll, slider, true);

	shadow->showOn(rpl::single(
		rpl::empty
	) | rpl::then(
		scroll->scrolls()
	) | rpl::map([=] { return scroll->scrollTop() > 0; }));
	shadow->setAttribute(Qt::WA_TransparentForMouseEvents);

	_vertical->resize(
		std::max(toggle->width(), slider->width()),
		_vertical->height());

	_vertical->sizeValue(
	) | rpl::on_next([=](QSize size) {
		const auto toggleh = toggle->height();
		const auto width = size.width();
		scroll->setGeometry(0, toggleh, width, size.height() - toggleh);
		shadow->setGeometry(0, toggleh, width, st::lineWidth);
	}, scroll->lifetime());

	_vertical->paintRequest() | rpl::on_next([=](QRect clip) {
		QPainter(_vertical).fillRect(clip, st::windowBg);
	}, _vertical->lifetime());

	_layoutRequests.fire({});

	startFillingSlider(scroll, slider, true);
}

void SubsectionTabs::detachToggle() {
	// The same toggle button object survives mode switches (the rest of the
	// strip is recreated): detach it before the old strip is deleted, so
	// keyboard focus - and the screen reader's focus - can stay on it
	// without the button being re-announced after every press.
	if (_toggle) {
		_toggle->setParent(nullptr);
	}
}

not_null<Ui::IconButton*> SubsectionTabs::ensureToggle(
		not_null<QWidget*> widget) {
	if (_toggle) {
		_toggle->setParent(widget);
	} else {
		_toggle = Ui::CreateChild<Ui::IconButton>(widget, st::chatTabsToggle);
		_toggle->setAccessibleName(tr::lng_sr_tabs_position(tr::now));
		_toggle->setClickedCallback([=] {
			toggleModes();
		});
	}
	_toggle->show();
	_toggle->move(0, 0);
	return _toggle;
}

void SubsectionTabs::setToggleAccessibleState(SubsectionTabsMode mode) {
	Expects(_toggle != nullptr);

	// The button keeps its action name; the description carries the current
	// position, so it is read after the name on focus and updated on every
	// mode switch (the button object survives switches and stays focused).
	const auto description = (mode == SubsectionTabsMode::Left)
		? tr::lng_sr_tabs_position_left(tr::now)
		: (mode == SubsectionTabsMode::Bottom)
		? tr::lng_sr_tabs_position_bottom(tr::now)
		: tr::lng_sr_tabs_position_top(tr::now);
	_toggle->setAccessibleDescription(description);
}

void SubsectionTabs::setupSlider(
		not_null<Ui::ScrollArea*> scroll,
		not_null<Ui::SubsectionSlider*> slider,
		bool vertical) {
	slider->setAccessibleName(_history->amMonoforumAdmin()
		? tr::lng_manage_monoforum(tr::now)
		: tr::lng_forum_topics_switch(tr::now));

	Ui::ScreenReaderModeActiveValue(
	) | rpl::on_next([=](bool active) {
		if (!active && activeWidget()->isAncestorOf(QApplication::focusWidget())) {
			_controller->widget()->setInnerFocus();
		}
	}, slider->lifetime());

	slider->setNavigationCallback([=](Ui::SubsectionTabTarget target) {
		using Target = Ui::SubsectionTabTarget;
		if (_navigating) {
			return;
		}
		auto thread = (target == Target::Active)
			? _active
			: not_null<Data::Thread*>(_history);
		if (target == Target::Last) {
			const auto list = subsectionList();
			if (list && !list->indexed()->empty()) {
				thread = (*std::prev(list->indexed()->end()))->thread();
			}
		}
		_navigating = true;
		const auto guard = gsl::finally([&] { _navigating = false; });
		auto i = ranges::find(_slice, thread, &Item::thread);
		if (i == end(_slice)) {
			_around = thread;
			refreshSlice();
			i = ranges::find(_slice, thread, &Item::thread);
		}
		const auto index = (i != end(_slice)) ? int(i - begin(_slice)) : 0;
		const auto button = slider->buttonAt(index);
		button->setFocus();
		if (target == Target::Last && !_afterSkipped.has_value()) {
			InvokeQueued(button, [=] {
				if (button->hasFocus() && !_loading) {
					_scrollCheckRequests.fire({});
				}
			});
		}
	});

	slider->sectionActivated() | rpl::on_next([=](int active) {
		if (_reordering) {
			return;
		}
		const auto guard = base::make_weak(slider);
		const auto newWindow = base::IsCtrlPressed();
		if (active >= 0 && active < _slice.size()) {
			const auto thread = _slice[active].thread;
			if (newWindow) {
				_controller->showInNewWindow(Window::SeparateId(thread));
				if (guard) {
					// This should activate current section.
					_refreshed.fire({});
				}
			} else {
				auto params = Window::SectionShow();
				params.way = Window::SectionShow::Way::ClearStack;
				params.animated = anim::type::instant;
				_controller->showThread(thread, ShowAtUnreadMsgId, params);
			}
		}
		if (guard) {
			_reorder->finishReordering();
		}
	}, slider->lifetime());

	_reorder->updates(
	) | rpl::on_next([=](Ui::SubsectionSliderReorder::Single data) {
		using State = Ui::SubsectionSliderReorder::State;
		if (data.state == State::Started) {
			++_reordering;
		} else {
			Ui::PostponeCall(slider, [=] {
				--_reordering;
			});
			if (data.state == State::Applied) {
				applyReorder(data.widget, data.oldPosition, data.newPosition);
				slider->recalculatePinnedPositions();
			}
		}
	}, slider->lifetime());

	slider->setIsReorderingCallback([=] {
		return _reordering > 0;
	});

	slider->sectionContextMenu() | rpl::on_next([=](
			Ui::SubsectionTabMenuRequest request) {
		if (request.index >= 0 && request.index < _slice.size()) {
			showThreadContextMenu(
				_slice[request.index].thread,
				request.position);
		}
	}, slider->lifetime());

	slider->requestShown(
	) | rpl::on_next([=](Ui::ScrollToRequest request) {
		const auto full = vertical ? scroll->height() : scroll->width();
		const auto tab = request.ymax - request.ymin;
		if (tab < full) {
			const auto add = std::min(full - tab, tab) / 2;
			request.ymax += add;
			request.ymin -= add;
		}
		const auto scrollValue = SliderScrollPosition(scroll, vertical);
		if (request.ymin < scrollValue) {
			ScrollSliderTo(scroll, vertical, request.ymin);
		} else if (request.ymax > scrollValue + full) {
			const auto value = std::min(request.ymin, request.ymax - full);
			ScrollSliderTo(scroll, vertical, value);
		}
	}, slider->lifetime());
}

void SubsectionTabs::startScrollChecking(
		not_null<Ui::ScrollArea*> scroll,
		not_null<Ui::SubsectionSlider*> slider,
		bool vertical) {
	rpl::merge(
		scroll->scrolls(),
		_scrollCheckRequests.events(),
		(vertical
			? scroll->heightValue()
			: scroll->widthValue()) | rpl::skip(1) | rpl::map_to(rpl::empty)
	) | rpl::on_next([=] {
		if (_navigating) {
			return;
		}
		const auto full = vertical ? scroll->height() : scroll->width();
		const auto scrollValue = SliderScrollPosition(scroll, vertical);
		const auto scrollMax = vertical
			? scroll->scrollTopMax()
			: scroll->scrollLeftMax();
		const auto availableFrom = scrollValue;
		const auto availableTill = (scrollMax - scrollValue);
		const auto needMore = (scrollMax <= 3 * full && _afterAvailable > 0);
		if (needMore) {
			_beforeLimit *= 2;
			_afterLimit *= 2;
		}
		if (availableFrom < full
			&& _beforeSkipped.value_or(0) > 0
			&& !_slice.empty()) {
			refreshAroundMiddle(scroll, slider);
		} else if (availableTill < full) {
			if (_afterAvailable > 0) {
				refreshAroundMiddle(scroll, slider);
			} else if (!_afterSkipped.has_value()) {
				_loading = true;
				loadMore();
			}
		} else if (needMore) {
			refreshAroundMiddle(scroll, slider);
		}
	}, scroll->lifetime());

	session().changes().peerUpdates(
		Data::PeerUpdate::Flag::Rights
	) | rpl::filter([=](const Data::PeerUpdate &update) {
		return (update.peer == _history->peer);
	}) | rpl::on_next([=] {
		if (_reorder) {
			_reorder->cancel();
			if (_history->peer->canManageTopics()) {
				_reorder->start();
			}
		}
	}, _lifetime);
}

void SubsectionTabs::startFillingSlider(
		not_null<Ui::ScrollArea*> scroll,
		not_null<Ui::SubsectionSlider*> slider,
		bool vertical) {
	// We need to fill the content after the initial size is set.

	using ImagePointer = std::shared_ptr<Ui::DynamicImage>;
	struct Cache {
		base::flat_map<not_null<PeerData*>, ImagePointer> userpics;
	};
	const auto cache = std::make_shared<Cache>();

	_refreshed.events_starting_with_copy(
		rpl::empty
	) | rpl::on_next([=] {
		using Appearance = SubsectionTabsAppearance;
		const auto manager = &_history->owner().customEmojiManager();
		const auto look = appearance();
		const auto paused = [=] {
			return _controller->isGifPausedAtLeastFor(
				Window::GifPauseReason::Any);
		};
		auto updated = Cache();
		auto sections = std::vector<Ui::SubsectionTab>();
		auto activeIndex = -1;
		auto fixedCount = 1; // 1 is the first button.
		auto pinnedCount = 0;
		for (const auto &item : _slice) {
			const auto index = int(sections.size());
			if (item.thread == _active) {
				activeIndex = index;
			}
			if (item.thread->fixedOnTopIndex()) {
				++fixedCount;
			}
			if (item.thread->isPinnedDialog(FilterId())
				&& item.thread->asTopic()) {
				++pinnedCount;
			}
			const auto textFg = [=] {
				return anim::color(
					st::windowSubTextFg,
					st::windowActiveTextFg,
					slider->buttonActive(slider->buttonAt(index)));
			};
			if (const auto topic = item.thread->asTopic()) {
				if (vertical) {
					const auto general = topic->isGeneral();
					sections.push_back({
						.text = { item.name },
						.userpic = (item.iconId
							? Ui::MakeEmojiThumbnail(
								&topic->owner(),
								Data::SerializeCustomEmojiId(item.iconId),
								paused,
								textFg)
							: Ui::MakeEmojiThumbnail(
								&topic->owner(),
								Data::TopicIconEmojiEntity({
									.title = (general
										? Data::ForumGeneralIconTitle()
										: item.name),
									.colorId = (general
										? Data::ForumGeneralIconColor(
											st::windowSubTextFg->c)
										: topic->colorId()),
								}),
								paused,
								textFg)),
					});
				} else {
					sections.push_back({
						.text = TopicTabText(topic, look),
					});
				}
			} else if (const auto sublist = item.thread->asSublist()) {
				const auto peer = sublist->sublistPeer();
				if (vertical) {
					auto was = cache->userpics[peer];
					auto userpic = updated.userpics[peer] = was
						? was
						: Ui::MakeUserpicThumbnail(peer);
					sections.push_back({
						.text = { peer->shortName() },
						.userpic = std::move(userpic),
					});
				} else if (look == Appearance::TextOnly) {
					sections.push_back({ .text = { peer->shortName() } });
				} else {
					auto text = Ui::Text::SingleCustomEmoji(
						manager->peerUserpicEmojiData(peer),
						u"@"_q);
					if (look != Appearance::IconsOnly) {
						text.append(' ').append(peer->shortName());
					}
					sections.push_back({ .text = std::move(text) });
				}
			// } else if (Data::IsBotUserCreatesTopics(item.thread->peer())) {
			// 	sections.push_back({
			// 		.text = { tr::lng_bot_new_chat(tr::now) },
			// 	});
			// 	if (vertical) {
			// 		auto &last = sections.back();
			// 		last.userpic = Ui::MakeNewChatSubsectionsThumbnail(
			// 			textFg);
			// 	}
			} else {
				sections.push_back({
					.text = { tr::lng_filters_all_short(tr::now) },
				});
				if (vertical) {
					auto &last = sections.back();
					last.userpic = Ui::MakeAllSubsectionsThumbnail(textFg);
				}
			}
			auto &section = sections.back();
			section.thread = item.thread;
			section.badges = item.badges;
		}
		*cache = std::move(updated);

		const auto focus = QApplication::focusWidget();
		const auto visibleFocus = base::make_weak((focus
			&& focus->parentWidget() == slider
			&& Ui::ScreenReaderModeActive()
			&& !focus->visibleRegion().isEmpty()) ? focus : nullptr);
		auto scrollSavingThread = (Data::Thread*)nullptr;
		auto scrollSavingShift = 0;
		auto scrollSavingIndex = -1;
		if (const auto count = slider->sectionsCount()) {
			const auto scrollValue = SliderScrollPosition(scroll, vertical);
			auto indexPosition = slider->lookupSectionPosition(0);
			for (auto index = 0; index != count; ++index) {
				const auto nextPosition = (index + 1 != count)
					? slider->lookupSectionPosition(index + 1)
					: (indexPosition + scrollValue + 1);
				if (indexPosition <= scrollValue && nextPosition > scrollValue) {
					scrollSavingThread = _sectionsSlice[index].thread;
					scrollSavingShift = scrollValue - indexPosition;
					break;
				}
				indexPosition = nextPosition;
			}
			scrollSavingIndex = scrollSavingThread
				? int(ranges::find(
					_slice,
					not_null(scrollSavingThread),
					&Item::thread
				) - begin(_slice))
				: -1;
			if (scrollSavingIndex == _slice.size()) {
				scrollSavingIndex = -1;
				for (auto index = 0; index != count; ++index) {
					const auto thread = _sectionsSlice[index].thread;
					const auto i = ranges::find(
						_slice,
						thread,
						&Item::thread);
					if (i != end(_slice)) {
						scrollSavingThread = thread;
						scrollSavingShift = scrollValue
							- slider->lookupSectionPosition(index);
						scrollSavingIndex = int(i - begin(_slice));
						break;
					}
				}
			}
		}
		const auto restoreFocus = slider->setSections({
			.tabs = std::move(sections),
			.context = Core::TextContext({
				.session = &session(),
			}),
			.fixed = fixedCount,
			.pinned = pinnedCount,
		}, paused);
		_reorder->clearPinnedIntervals();
		_reorder->addPinnedInterval(0, 1);
		if (pinnedCount > 1) {
			const auto from = 1 + pinnedCount;
			_reorder->addPinnedInterval(from, slider->sectionsCount() - from);
		}

		_sectionsSlice = _slice;
		Assert(slider->sectionsCount() == _slice.size());

		const auto sectionsCount = slider->sectionsCount();
		for (auto i = 0; i != sectionsCount; ++i) {
			// Include the title even when only icons are displayed.
			auto parts = QStringList();
			const auto &item = _slice[i];
			if (const auto sublist = item.thread->asSublist()) {
				parts.push_back(sublist->sublistPeer()->shortName());
			} else if (item.thread->asTopic()) {
				parts.push_back(item.name);
			} else {
				parts.push_back(tr::lng_filters_all_short(tr::now));
			}
			const auto &badges = item.badges;
			if (badges.unreadCounter > 0) {
				parts.push_back(tr::lng_sr_chat_unread(
					tr::now,
					lt_count,
					badges.unreadCounter));
			} else if (badges.unread) {
				parts.push_back(tr::lng_settings_quick_dialog_action_unread(tr::now));
			}
			if (badges.mention) {
				parts.push_back(tr::lng_sr_chat_mention(tr::now));
			}
			if (badges.reaction) {
				parts.push_back(tr::lng_sr_chat_unread_reaction(tr::now));
			}
			if (item.thread != _history
				&& item.thread->isPinnedDialog(FilterId())) {
				parts.push_back(tr::lng_sr_chat_pinned(tr::now));
			}
			slider->buttonAt(i)->setAccessibleName(parts.join(u", "_q));
		}
		const auto ignoreActiveScroll = (scrollSavingIndex >= 0);
		const auto focusActive = restoreFocus && Ui::ScreenReaderModeActive();
		slider->setActiveSectionFast(
			activeIndex,
			ignoreActiveScroll || focusActive || _navigating);
		if (focusActive) {
			slider->buttonAt(std::max(activeIndex, 0))->setFocus();
		}

		_reorder->cancel();
		if ((pinnedCount > 1) && _history->peer->canManageTopics()) {
			_reorder->start();
		}

		if (ignoreActiveScroll) {
			Assert(scrollSavingIndex < slider->sectionsCount());
			auto position = scrollSavingShift
				+ slider->lookupSectionPosition(scrollSavingIndex);
			if (visibleFocus && visibleFocus->hasFocus()) {
				const auto from = vertical
					? visibleFocus->y()
					: visibleFocus->x();
				const auto size = vertical
					? visibleFocus->height()
					: visibleFocus->width();
				position = Ui::ComputeScrollTo(
					from,
					from + size,
					0,
					vertical ? scroll->scrollTopMax() : scroll->scrollLeftMax(),
					position,
					vertical ? scroll->height() : scroll->width());
			}
			ScrollSliderTo(scroll, vertical, position);
		}

		_scrollCheckRequests.fire({});
	}, scroll->lifetime());

	startScrollChecking(scroll, slider, vertical);
}

void SubsectionTabs::showThreadContextMenu(
		not_null<Data::Thread*> thread,
		QPoint position) {
	_menu = nullptr;
	_menu = base::make_unique_q<Ui::PopupMenu>(
		activeWidget(),
		st::popupMenuExpandedSeparator);

	const auto addAction = Ui::Menu::CreateAddActionCallback(_menu);
	Window::FillDialogsEntryMenu(
		_controller,
		Dialogs::EntryState{
			.key = Dialogs::Key{ thread },
			.section = Dialogs::EntryState::Section::SubsectionTabsMenu,
		},
		addAction);
	if (thread == _history && !_vertical) {
		addAction({
			.text = tr::lng_filters_tabs_subtitle(tr::now),
			.handler = nullptr,
			.icon = &st::menuIconCustomize,
			.fillSubmenu = [&](not_null<Ui::PopupMenu*> menu) {
				fillAppearanceMenu(menu);
			},
		});
	}
	if (_menu->empty()) {
		_menu = nullptr;
	} else {
		_menu->popup(position);
	}
}

void SubsectionTabs::fillAppearanceMenu(not_null<Ui::PopupMenu*> menu) {
	using Appearance = SubsectionTabsAppearance;
	const auto current = appearance();
	const auto add = [&](Appearance value, const QString &text) {
		menu->addAction(text, [=] {
			setAppearance(value);
		}, (value == current) ? &st::mediaPlayerMenuCheck : nullptr);
	};
	add(Appearance::TextOnly, tr::lng_filters_tabs_text(tr::now));
	add(Appearance::TextAndIcons, tr::lng_filters_tabs_text_icons(tr::now));
	add(Appearance::IconsOnly, tr::lng_filters_tabs_icons(tr::now));
}

SubsectionTabsAppearance SubsectionTabs::appearance() const {
	return SubsectionTabsAppearance(storedField(kAppearanceShift));
}

void SubsectionTabs::setAppearance(SubsectionTabsAppearance value) {
	if (appearance() == value) {
		return;
	}
	storeField(kAppearanceShift, qint32(value));
	_refreshed.fire({});
}

qint32 SubsectionTabs::storedField(int shift) const {
	return ExtractField(
		_history->session().settings().subsectionTabsMode(
			_history->peer->id),
		shift);
}

void SubsectionTabs::storeField(int shift, qint32 value) {
	auto &settings = session().settings();
	const auto peerId = _history->peer->id;
	settings.setSubsectionTabsMode(
		peerId,
		ReplaceField(settings.subsectionTabsMode(peerId), shift, value));
	session().saveSettingsDelayed();
}

void SubsectionTabs::loadMore() {
	if (const auto forum = _history->peer->forum()) {
		forum->requestTopics();
	} else if (const auto monoforum = _history->peer->monoforum()) {
		monoforum->loadMore();
	} else {
		Unexpected("Peer in SubsectionTabs::loadMore.");
	}
}

rpl::producer<> SubsectionTabs::dataChanged() const {
	if (const auto forum = _history->peer->forum()) {
		return forum->chatsListChanges();
	} else if (const auto monoforum = _history->peer->monoforum()) {
		return monoforum->chatsListChanges();
	} else {
		Unexpected("Peer in SubsectionTabs::dataChanged.");
	}
}

void SubsectionTabs::toggleModes() {
	Expects((_horizontal || _vertical || _bottom) && _shadow);

	const auto parent = activeWidget()->parentWidget();
	const auto current = storedField(kModeShift);
	const auto next = (current == qint32(SubsectionTabsMode::Top))
		? SubsectionTabsMode::Bottom
		: (current == qint32(SubsectionTabsMode::Bottom))
		? SubsectionTabsMode::Left
		: SubsectionTabsMode::Top;
	storeField(kModeShift, qint32(next));

	// The strip is recreated in the new position, but the toggle button
	// object itself survives (the setup detaches and reparents it). Clear
	// focus for the duration of the rebuild - so hiding it can't hand focus
	// to another widget - and put it back on the very same button after:
	// with no intermediate focus changes and an unchanged focus target, the
	// screen reader stays silent instead of re-announcing the button.
	const auto hadFocus = _toggle && _toggle->hasFocus();
	if (hadFocus) {
		_toggle->clearFocus();
	}
	if (next == SubsectionTabsMode::Left) {
		setupVertical(parent);
	} else if (next == SubsectionTabsMode::Bottom) {
		setupHorizontal(parent, true);
	} else {
		setupHorizontal(parent, false);
	}
	if (hadFocus && _toggle) {
		_toggle->setFocus();
	}
}

bool SubsectionTabs::dying() const {
	return !UsedFor(_history);
}

rpl::producer<> SubsectionTabs::removeRequests() const {
	if (const auto forum = _history->peer->forum()) {
		return forum->destroyed();
	} else if (const auto monoforum = _history->peer->monoforum()) {
		return monoforum->destroyed();
	} else {
		Unexpected("Peer in SubsectionTabs::removeRequests.");
	}
}

void SubsectionTabs::extractToParent(not_null<Ui::RpWidget*> parent) {
	Expects((_horizontal || _vertical || _bottom) && _shadow);

	const auto widget = activeWidget();
	widget->hide();
	widget->setParent(parent);
	_shadow->hide();
	_shadow->setParent(parent);
}

void SubsectionTabs::setBoundingRect(QRect boundingRect) {
	Expects((_horizontal || _vertical || _bottom) && _shadow);

	if (_horizontal) {
		_horizontal->setGeometry(
			boundingRect.x(),
			boundingRect.y(),
			boundingRect.width(),
			_horizontal->height());
		_shadow->setGeometry(
			boundingRect.x(),
			_horizontal->y() + _horizontal->height() - st::lineWidth,
			boundingRect.width(),
			st::lineWidth);
	} else if (_vertical) {
		_vertical->setGeometry(
			boundingRect.x(),
			boundingRect.y(),
			_vertical->width(),
			boundingRect.height());
		_shadow->setGeometry(
			_vertical->x() + _vertical->width(),
			boundingRect.y(),
			st::lineWidth,
			boundingRect.height());
	} else {
		_bottom->setGeometry(
			boundingRect.x(),
			boundingRect.y() + boundingRect.height()
				- _bottom->height(),
			boundingRect.width(),
			_bottom->height());
		_shadow->setGeometry(
			boundingRect.x(),
			_bottom->y(),
			boundingRect.width(),
			st::lineWidth);
	}
}

rpl::producer<> SubsectionTabs::layoutRequests() const {
	return _layoutRequests.events();
}

int SubsectionTabs::leftSkip() const {
	return _vertical ? _vertical->width() : 0;
}

int SubsectionTabs::topSkip() const {
	return _horizontal ? (_horizontal->height() - st::lineWidth) : 0;
}

int SubsectionTabs::bottomSkip() const {
	return _bottom ? (_bottom->height() - st::lineWidth) : 0;
}

void SubsectionTabs::raise() {
	Expects((_horizontal || _vertical || _bottom) && _shadow);

	activeWidget()->raise();
	_shadow->raise();
}

void SubsectionTabs::show() {
	setVisible(true);
}

void SubsectionTabs::hide() {
	setVisible(false);
}

void SubsectionTabs::setVisible(bool shown) {
	Expects((_horizontal || _vertical || _bottom) && _shadow);

	activeWidget()->setVisible(shown);
	_shadow->setVisible(shown);
}

void SubsectionTabs::track() {
	using Event = Data::Session::ChatListEntryRefresh;
	if (const auto forum = _history->peer->forum()) {
		forum->topicDestroyed(
		) | rpl::on_next([=](not_null<Data::ForumTopic*> topic) {
			if (_around == topic) {
				_around = _history;
				refreshSlice();
			} else if (ranges::contains(
					_slice,
					not_null<Data::Thread*>(topic),
					&Item::thread)) {
				refreshSlice();
			}
		}, _lifetime);

		forum->topicsList()->unreadStateChanges(
		) | rpl::on_next([=] {
			scheduleRefresh();
		}, _lifetime);

		forum->owner().chatListEntryRefreshes(
		) | rpl::filter([=](const Event &event) {
			const auto topic = event.filterId ? nullptr : event.key.topic();
			return (topic && topic->forum() == forum);
		}) | rpl::on_next([=] {
			scheduleRefresh();
		}, _lifetime);

		forum->session().changes().topicUpdates(
			Data::TopicUpdate::Flag::Title
			| Data::TopicUpdate::Flag::IconId
			| Data::TopicUpdate::Flag::ColorId
		) | rpl::filter([=](const Data::TopicUpdate &update) {
			return update.topic->forum() == forum;
		}) | rpl::on_next([=] {
			scheduleRefresh();
		}, _lifetime);
	} else if (const auto monoforum = _history->peer->monoforum()) {
		monoforum->sublistDestroyed(
		) | rpl::on_next([=](not_null<Data::SavedSublist*> sublist) {
			if (_around == sublist) {
				_around = _history;
				refreshSlice();
			} else if (ranges::contains(
					_slice,
					not_null<Data::Thread*>(sublist),
					&Item::thread)) {
				refreshSlice();
			}
		}, _lifetime);

		monoforum->chatsList()->unreadStateChanges(
		) | rpl::on_next([=] {
			scheduleRefresh();
		}, _lifetime);

		monoforum->owner().chatListEntryRefreshes(
		) | rpl::filter([=](const Event &event) {
			const auto sublist = event.filterId
				? nullptr
				: event.key.sublist();
			return (sublist && sublist->parent() == monoforum);
		}) | rpl::on_next([=] {
			scheduleRefresh();
		}, _lifetime);
	} else {
		Unexpected("Peer in SubsectionTabs::track.");
	}
}

void SubsectionTabs::refreshAroundMiddle(
		not_null<Ui::ScrollArea*> scroll,
		not_null<Ui::SubsectionSlider*> slider) {
	Expects(!_slice.empty());

	const auto full = _vertical ? scroll->height() : scroll->width();
	const auto scrollValue = SliderScrollPosition(scroll, _vertical);
	const auto scrollMax = _vertical
		? scroll->scrollTopMax()
		: scroll->scrollLeftMax();

	auto best = -1;
	auto bestDistance = -1;
	const auto ideal = scrollValue + (full / 2);
	for (auto i = 0, count = int(_slice.size()); i != count; ++i) {
		const auto a = slider->lookupSectionPosition(i);
		const auto b = (i + 1 == count)
			? (full + scrollMax)
			: slider->lookupSectionPosition(i + 1);
		const auto middle = (a + b) / 2;
		const auto distance = std::abs(middle - ideal);
		if (best < 0 || distance < bestDistance) {
			best = i;
			bestDistance = distance;
		}
	}

	Assert(best >= 0 && best < _slice.size());

	_around = _slice[best].thread;
	refreshSlice();
}

Dialogs::MainList *SubsectionTabs::subsectionList() const {
	const auto forum = _history->peer->forum();
	const auto monoforum = _history->peer->monoforum();
	Assert(forum || monoforum);

	return forum ? forum->topicsList() : monoforum->chatsList();
}

void SubsectionTabs::refreshSlice() {
	_refreshScheduled = false;

	const auto list = subsectionList();
	auto slice = std::vector<Item>();
	slice.reserve(_slice.size() + 10);
	const auto guard = gsl::finally([&] {
		if (_slice != slice) {
			_slice = std::move(slice);
			_refreshed.fire({});
			Assert((!_horizontal && !_vertical && !_bottom)
				|| (_slice.size() == _sectionsSlice.size()));
		}
	});
	const auto push = [&](not_null<Data::Thread*> thread) {
		const auto topic = thread->asTopic();
		const auto sublist = thread->asSublist();
		auto badges = [&] {
			if (!topic && !sublist) {
				return Dialogs::BadgesState();
			} else if (thread->chatListUnreadState().known) {
				return thread->chatListBadgesState();
			}
			const auto i = ranges::find(_slice, thread, &Item::thread);
			if (i != end(_slice)) {
				// While the unread count is unknown (possibly loading)
				// we can preserve the old badges state, because it won't
				// glitch that way when we stop knowing it for a moment.
				return i->badges;
			}
			return thread->chatListBadgesState();
		}();
		if (topic && badges.unreadCounter <= 0) {
			// Don't show the small indicators for non-visited unread topics.
			badges.unread = false;
		}
		slice.push_back({
			.thread = thread,
			.badges = badges,
			.iconId = topic ? topic->iconId() : DocumentId(),
			.name = thread->chatListName(),
		});
	};
	if (!list) {
		push(_history);
		_beforeSkipped = _afterSkipped = 0;
		_afterAvailable = 0;
		return;
	}
	const auto &chats = list->indexed()->all();
	auto i = (_around == _history)
		? chats.end()
		: ranges::find(chats, _around, [](not_null<Dialogs::Row*> row) {
			return not_null(row->thread());
		});
	if (i == chats.end()) {
		i = chats.begin();
	}
	const auto takeBefore = std::min(_beforeLimit, int(i - chats.begin()));
	const auto takeAfter = std::min(_afterLimit, int(chats.end() - i));
	const auto from = i - takeBefore;
	const auto till = i + takeAfter;
	_beforeSkipped = std::max(0, int(from - chats.begin()));
	_afterAvailable = std::max(0, int(chats.end() - till));
	_afterSkipped = list->loaded() ? _afterAvailable : std::optional<int>();
	if (from == chats.begin()) {
		push(_history);
	}
	for (auto i = from; i != till; ++i) {
		push((*i)->thread());
	}
}

void SubsectionTabs::scheduleRefresh() {
	if (_refreshScheduled) {
		return;
	}
	_refreshScheduled = true;
	InvokeQueued(_shadow, [=] {
		if (_refreshScheduled) {
			refreshSlice();
		}
	});
}

Main::Session &SubsectionTabs::session() {
	return _history->session();
}

Ui::RpWidget *SubsectionTabs::activeWidget() const {
	return _horizontal ? _horizontal : _vertical ? _vertical : _bottom;
}

bool SubsectionTabs::switchTo(
		not_null<Data::Thread*> thread,
		not_null<Ui::RpWidget*> parent) {
	Expects((_horizontal || _vertical || _bottom) && _shadow);

	if (thread->owningHistory() != _history) {
		return false;
	}
	_active = thread;
	const auto widget = activeWidget();
	widget->setParent(parent);
	widget->show();
	_shadow->setParent(parent);
	_shadow->show();
	_refreshed.fire({});
	return true;
}

bool SubsectionTabs::UsedFor(not_null<Data::Thread*> thread) {
	const auto history = thread->owningHistory();
	return history->amMonoforumAdmin()
		|| history->peer->displaySubsectionTabs();
}

void SubsectionTabs::applyReorder(
		not_null<Ui::RpWidget*> widget,
		int oldPosition,
		int newPosition) {
	if (newPosition == oldPosition) {
		return;
	}

	Assert(oldPosition >= 0 && oldPosition < _slice.size());
	Assert(newPosition >= 0 && newPosition < _slice.size());

	base::reorder(_slice, oldPosition, newPosition);

	if (const auto forum = _history->asForum()) {
		auto topicIds = QVector<MTPint>();
		for (const auto &item : _slice) {
			if (item.thread->isPinnedDialog(FilterId())) {
				if (const auto topic = item.thread->asTopic()) {
					topicIds.push_back(MTP_int(topic->rootId()));
				}
			}
		}
		forum->topicsList()->pinned()->applyList(forum, topicIds);
		session().api().savePinnedOrder(forum);
	}
}

} // namespace HistoryView
