/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "info/media/info_media_list_widget.h"

#include "base/platform/base_platform_info.h"
#include "base/call_delayed.h"
#include "base/weak_ptr.h"
#include "boxes/delete_messages_box.h"
#include "boxes/sticker_set_box.h" // StickerPremiumMark
#include "core/application.h"
#include "core/click_handler_types.h"
#include "core/file_utilities.h"
#include "data/data_chat_participant_status.h"
#include "data/data_document.h"
#include "data/data_download_manager.h"
#include "data/data_file_click_handler.h"
#include "data/data_forum_topic.h"
#include "data/data_histories.h"
#include "data/data_media_types.h"
#include "data/data_peer_values.h"
#include "data/data_photo.h"
#include "data/data_saved_sublist.h"
#include "data/data_session.h"
#include "data/data_stories.h"
#include "history/view/media/history_view_save_document_action.h"
#include "history/view/history_view_context_menu.h"
#include "history/view/history_view_cursor_state.h"
#include "history/view/history_view_service_message.h"
#include "history/history.h"
#include "history/history_item.h"
#include "history/history_item_helpers.h"
#include "info/downloads/info_downloads_provider.h"
#include "info/global_media/info_global_media_provider.h"
#include "info/media/info_media_common.h"
#include "info/media/info_media_grid_zoom.h"
#include "info/media/info_media_list_section.h"
#include "info/media/info_media_provider.h"
#include "info/saved/info_saved_music_provider.h"
#include "info/stories/info_stories_provider.h"
#include "info/info_controller.h"
#include "lang/lang_keys.h"
#include "lang/lang_numbers_animation.h"
#include "layout/layout_selection.h"
#include "main/main_account.h"
#include "main/main_app_config.h"
#include "main/main_session.h"
#include "mainwidget.h"
#include "mainwindow.h"
#include "media/player/media_player_instance.h"
#include "media/stories/media_stories_controller.h"
#include "media/stories/media_stories_share.h" // PrepareShareBox.
#include "media/stories/media_stories_stealth.h"
#include "media/stories/media_stories_undo.h"
#include "menu/menu_item_download_files.h"
#include "ui/boxes/confirm_box.h"
#include "ui/chat/chat_style.h"
#include "ui/controls/delete_message_context_action.h"
#include "ui/toast/toast.h"
#include "ui/widgets/menu/menu_add_action_callback.h"
#include "ui/widgets/menu/menu_add_action_callback_factory.h"
#include "ui/widgets/popup_menu.h"
#include "ui/cached_round_corners.h"
#include "ui/inactive_press.h"
#include "ui/painter.h"
#include "ui/rect.h"
#include "ui/ui_utility.h"
#include "window/window_peer_menu.h"
#include "window/window_session_controller.h"

#include "styles/style_chat.h"
#include "styles/style_chat_helpers.h"
#include "styles/style_credits.h" // giftBoxHiddenMark
#include "styles/style_info.h"
#include "styles/style_layers.h"
#include "styles/style_menu_icons.h"

#include <QtCore/QMimeData>
#include <QtGui/QClipboard>
#include <QtWidgets/QApplication>

namespace Info {
namespace Media {
namespace {

constexpr auto kMediaCountForSearch = 10;

} // namespace

struct ListWidget::DateBadge {
	DateBadge(
		Type type,
		bool show,
		Fn<void()> checkCallback,
		Fn<void()> hideCallback);

	SingleQueuedInvokation check;
	base::Timer hideTimer;
	Ui::Animations::Simple opacity;
	Ui::CornersPixmaps corners;
	const bool enabled;
	bool shown = false;
	QString text;
	int textWidth = 0;
	QRect rect;
};

[[nodiscard]] std::unique_ptr<ListProvider> MakeProvider(
		not_null<AbstractController*> controller) {
	if (controller->isDownloads()) {
		return std::make_unique<Downloads::Provider>(controller);
	} else if (controller->musicPeer()) {
		return std::make_unique<Saved::MusicProvider>(controller);
	} else if (controller->storiesPeer()) {
		return std::make_unique<Stories::Provider>(controller);
	} else if (controller->section().type() == Section::Type::GlobalMedia) {
		return std::make_unique<GlobalMedia::Provider>(controller);
	}
	return std::make_unique<Provider>(controller);
}

bool ListWidget::isAfter(
		const MouseState &a,
		const MouseState &b) const {
	if (a.item != b.item) {
		return _provider->isAfter(a.item, b.item);
	}
	const auto xAfter = a.cursor.x() - b.cursor.x();
	const auto yAfter = a.cursor.y() - b.cursor.y();
	return (xAfter + yAfter >= 0);
}

bool ListWidget::SkipSelectFromItem(const MouseState &state) {
	if (state.cursor.y() >= state.size.height()
		|| state.cursor.x() >= state.size.width()) {
		return true;
	}
	return false;
}

bool ListWidget::SkipSelectTillItem(const MouseState &state) {
	if (state.cursor.x() < 0 || state.cursor.y() < 0) {
		return true;
	}
	return false;
}

ListWidget::DateBadge::DateBadge(
	Type type,
	bool show,
	Fn<void()> checkCallback,
	Fn<void()> hideCallback)
: check(std::move(checkCallback))
, hideTimer(std::move(hideCallback))
, enabled(show
	&& (type == Type::Photo
		|| type == Type::Video
		|| type == Type::PhotoVideo
		|| type == Type::GIF)) {
}

ListWidget::ListWidget(
	QWidget *parent,
	not_null<AbstractController*> controller,
	std::unique_ptr<ListProvider> provider)
: RpWidget(parent)
, _controller(controller)
, _provider(provider ? std::move(provider) : MakeProvider(_controller))
, _sectionsSortedById(!controller->isDownloads()
	&& !controller->isGlobalMedia()
	&& _provider->orderedByItemId())
, _checkMoveToOtherViewer([=] { checkMoveToOtherViewer(); })
, _rowsScrollCache([=] { update(); })
, _dateBadge(std::make_unique<DateBadge>(
	_provider->type(),
	_provider->showScrollDateBadge(),
	[=] { scrollDateCheck(); },
	[=] { scrollDateHide(); }))
, _selectedLimit(MaxSelectedItems)
, _storiesAddToAlbumId(controller->storiesAddToAlbumId())
, _hiddenMark(std::make_unique<StickerPremiumMark>(
		&_controller->session(),
		st::giftBoxHiddenMark,
		RectPart::Center)) {
	_zoom = std::make_unique<ListZoom>(this);
	start();
}

Main::Session &ListWidget::session() const {
	return _controller->session();
}

void ListWidget::start() {
	setMouseTracking(true);

	_controller->setSearchEnabledByContent(false);

	style::PaletteChanged(
	) | rpl::on_next([=] {
		_rowsScrollCache.clear();
	}, lifetime());

	_provider->layoutRemoved(
	) | rpl::on_next([=](not_null<BaseLayout*> layout) {
		if (_overLayout == layout) {
			_overLayout = nullptr;
		}
		if (_reorderState.item == layout) {
			dropReorderState();
		}
		if (!_shiftAnimations.empty()) {
			// Shift animation callbacks capture layout pointers, so
			// they must be dropped while all the layouts are alive.
			_shiftAnimations.clear();
			_activeShiftAnimations = 0;
			resetAllItemShifts();
		}
		_heavyLayouts.remove(layout);
		_rowsScrollCache.invalidate(GetLayoutCacheKey(layout));
		removeLayoutFromSections(layout);
	}, lifetime());

	_provider->refreshed(
	) | rpl::on_next([=] {
		refreshRows();
	}, lifetime());

	if (_controller->isDownloads()) {
		_provider->refreshViewer();

		_controller->searchQueryValue(
		) | rpl::on_next([this](QString &&query) {
			_provider->setSearchQuery(std::move(query));
		}, lifetime());
	} else if (_controller->storiesPeer()) {
		setupStoriesTrackIds();
		trackSession(&session());
		restart();
	} else if (_controller->musicPeer()) {
		trackSession(&session());
		restart();
	} else {
		trackSession(&session());

		(_controller->key().isGlobalMedia()
			? _controller->searchQueryValue()
			: _controller->mediaSourceQueryValue()
		) | rpl::on_next([this] {
			restart();
		}, lifetime());

		if (dynamic_cast<Provider*>(_provider.get())
			|| globalMediaProvider()) {
			session().data().histories().pendingMessages().changes(
			) | rpl::on_next([=](not_null<History*> history) {
				if (_controller->isGlobalMedia()
					|| _controller->peer() == history->peer
					|| _controller->migrated() == history->peer) {
					refreshRows();
				}
			}, lifetime());

			session().data().itemViewRefreshRequest(
			) | rpl::on_next([=](not_null<const HistoryItem*> item) {
				const auto layout = _provider->lookupLayout(item);
				if (!layout
					|| layout->getItem() != item
					|| !LayoutAvailabilityChanged(layout)) {
					return;
				}
				_contextMenu = nullptr;
				_scrollTopState = ListScrollTopState();
				_zoom = std::make_unique<ListZoom>(this);
				restart();
				update();
			}, lifetime());
		}

		if (_provider->type() == Type::File) {
			// For downloads manager.
			session().data().itemVisibilityQueries(
			) | rpl::filter([=](
					const Data::Session::ItemVisibilityQuery &query) {
				return !query.view
					&& _provider->isPossiblyMyItem(query.item)
					&& isVisible();
			}) | rpl::on_next([=](
					const Data::Session::ItemVisibilityQuery &query) {
				if (const auto found = findItemByItem(query.item)) {
					if (itemVisible(found->layout)) {
						*query.isVisible = true;
					}
				}
			}, lifetime());
		}
	}

	setupSelectRestriction();
}

void ListWidget::subscribeToSession(
		not_null<Main::Session*> session,
		rpl::lifetime &lifetime) {
	session->downloaderTaskFinished(
	) | rpl::on_next([=] {
		_rowsScrollCache.clear();
		update();
	}, lifetime);

	session->data().itemLayoutChanged(
	) | rpl::on_next([this](auto item) {
		itemLayoutChanged(item);
	}, lifetime);

	session->data().itemRemoved(
	) | rpl::on_next([this](auto item) {
		itemRemoved(item);
	}, lifetime);

	session->data().itemRepaintRequest(
	) | rpl::on_next([this](auto item) {
		repaintItem(item);
	}, lifetime);

	session->data().itemDataChanges(
	) | rpl::on_next([=](not_null<HistoryItem*> item) {
		if (const auto found = findItemByItem(item)) {
			found->layout->itemDataChanged();
		}
	}, lifetime);
}

void ListWidget::setupSelectRestriction() {
	_provider->hasSelectRestrictionChanges(
	) | rpl::filter([=] {
		return _provider->hasSelectRestriction() && hasSelectedItems();
	}) | rpl::on_next([=] {
		clearSelected();
		if (_mouseAction == MouseAction::PrepareSelect) {
			mouseActionCancel();
		}
	}, lifetime());
}

void ListWidget::setupStoriesTrackIds() {
	if (!_storiesAddToAlbumId) {
		return;
	}
	const auto peerId = _controller->storiesPeer()->id;
	const auto stories = &session().data().stories();

	constexpr auto kArchive = Data::kStoriesAlbumIdArchive;
	const auto key = Data::StoryAlbumIdsKey{ peerId, kArchive };
	rpl::single(rpl::empty) | rpl::then(
		stories->albumIdsChanged() | rpl::filter(
			rpl::mappers::_1 == key
		) | rpl::to_empty
	) | rpl::on_next([=] {
		const auto albumId = _storiesAddToAlbumId;
		const auto &ids = stories->albumKnownInArchive(peerId, albumId);
		if (_storiesInAlbum != ids) {
			for (const auto id : ids) {
				if (_storiesInAlbum.emplace(id).second) {
					_storyMsgsToMarkSelected.emplace(StoryIdToMsgId(id));
				}
			}
			if (_storiesInAlbum.size() > ids.size()) {
				for (auto i = begin(_storiesInAlbum); i != end(_storiesInAlbum);) {
					if (ids.contains(*i)) {
						++i;
					} else {
						_storyMsgsToMarkSelected.remove(StoryIdToMsgId(*i));
						i = _storiesInAlbum.erase(i);
					}
				}
			}
		}
	}, lifetime());

	if (!stories->albumIdsCountKnown(peerId, _storiesAddToAlbumId)) {
		stories->albumIdsLoadMore(peerId, _storiesAddToAlbumId);
	}

	const auto akey = Data::StoryAlbumIdsKey{ peerId, _storiesAddToAlbumId };
	rpl::single(rpl::empty) | rpl::then(
		stories->albumIdsChanged() | rpl::filter(
			rpl::mappers::_1 == akey
		) | rpl::to_empty
	) | rpl::on_next([=] {
		_storiesAddToAlbumTotal = stories->albumIdsCount(
			peerId,
			_storiesAddToAlbumId);

		const auto albumId = _storiesAddToAlbumId;
		const auto &ids = stories->albumKnownInArchive(peerId, albumId);
		const auto loadedCount = int(ids.size());
		const auto total = std::max(_storiesAddToAlbumTotal, loadedCount);
		const auto nonLoadedInAlbum = total - loadedCount;

		const auto appConfig = &_controller->session().appConfig();
		const auto totalLimit = appConfig->storiesAlbumLimit();

		_selectedLimit = std::max(totalLimit - nonLoadedInAlbum, 0);
	}, lifetime());
}

rpl::producer<int> ListWidget::scrollToRequests() const {
	return _scrollToRequests.events();
}

std::optional<int> ListWidget::fullCount() const {
	return _provider->fullCount();
}

rpl::producer<std::optional<int>> ListWidget::fullCountValue() const {
	return _fullCountUpdates.events_starting_with(fullCount());
}

auto ListWidget::globalMediaSliceViewValue() const
-> rpl::producer<std::optional<GlobalMediaSliceView>> {
	return _globalMediaSliceViewChanges.events_starting_with_copy(
		_globalMediaSliceView);
}

rpl::producer<> ListWidget::globalMediaSliceRefreshStarts() const {
	return _globalMediaSliceRefreshStarts.events();
}

bool ListWidget::globalMediaSliceRefreshInProgress() const {
	return _globalMediaSliceRefreshInProgress;
}

void ListWidget::setGlobalMediaEmbeddedViewport() {
	_globalMediaEmbeddedViewport = true;
}

rpl::producer<SelectedItems> ListWidget::selectedListValue() const {
	return _selectedListStream.events_starting_with(
		collectSelectedItems());
}

int ListWidget::heightForFirstRows(int count) const {
	if (count <= 0) {
		return 0;
	} else if (_sections.empty()) {
		return heightNoMargins();
	}
	for (const auto &section : _sections) {
		if (!section.isOneColumn()) {
			return heightNoMargins();
		}
	}
	auto result = padding().top();
	auto remaining = count;
	for (const auto &section : _sections) {
		const auto &items = section.items();
		const auto rows = int(items.size());
		if (rows <= remaining) {
			result += section.height();
			remaining -= rows;
			if (!remaining) {
				return result;
			}
			continue;
		}
		const auto item = items[remaining - 1];
		return result + item->position() + item->height();
	}
	return result;
}

bool ListWidget::allRowsDisplayed() const {
	const auto count = fullCount();
	if (!count) {
		return false;
	}
	const auto displayed = ranges::accumulate(
		_sections,
		0,
		[](int result, const ListSection &section) {
			return result + int(section.items().size());
		});
	return (displayed == *count);
}

bool ListWidget::hasRows() const {
	return !_sections.empty();
}

void ListWidget::selectionAction(SelectionAction action) {
	switch (action) {
	case SelectionAction::Clear: clearSelected(); return;
	case SelectionAction::Forward: forwardSelected(); return;
	case SelectionAction::Delete: deleteSelected(); return;
	case SelectionAction::ToggleStoryToProfile:
		toggleStoryInProfileSelected(true);
		return;
	case SelectionAction::ToggleStoryToArchive:
		toggleStoryInProfileSelected(false);
		return;
	case SelectionAction::ToggleStoryPin: toggleStoryPinSelected(); return;
	}
}

void ListWidget::setSelectOnClick(bool enabled) {
	_selectOnClick = enabled;
}

void ListWidget::selectItem(not_null<HistoryItem*> item) {
	if (!_provider->hasSelectRestriction()
		&& _provider->isMyItem(item)) {
		applyItemSelection(item, FullSelection);
	}
}

void ListWidget::selectAll() {
	if (_provider->hasSelectRestriction()) {
		return;
	}
	for (const auto &section : _sections) {
		for (const auto &layout : section.items()) {
			const auto item = layout->getItem();
			const auto data = _provider->computeSelectionData(
				item,
				FullSelection);
			ChangeItemSelection(
				_selected,
				item,
				data,
				_selectedLimit);
		}
	}
	update();
	pushSelectedItems();
}

void ListWidget::setContextMenuFactory(ContextMenuFactory factory) {
	_contextMenuFactory = std::move(factory);
}

void ListWidget::setSelectedLimit(int limit) {
	_selectedLimit = std::max(limit, 0);
}

void ListWidget::setPreloadEnabled(bool enabled) {
	if (_preloadEnabled == enabled) {
		return;
	}
	_preloadEnabled = enabled;
	if (_preloadEnabled) {
		checkMoveToOtherViewer();
	}
}

void ListWidget::setReorderDescriptor(ReorderDescriptor descriptor) {
	_reorderDescriptor = std::move(descriptor);
	if (!_reorderDescriptor.save) {
		cancelReorder();
	}
}

QRect ListWidget::getCurrentSongGeometry() {
	const auto type = AudioMsgId::Type::Song;
	const auto current = ::Media::Player::instance()->current(type);
	if (const auto document = current.audio()) {
		const auto contextId = current.contextId();
		if (const auto item = document->owner().message(contextId)) {
			if (const auto found = findItemByItem(item)) {
				return found->geometry;
			}
		}
	}
	return QRect(0, 0, width(), 0);
}

void ListWidget::restart() {
	mouseActionCancel();

	_overLayout = nullptr;
	_sections.clear();
	_heavyLayouts.clear();
	_rowsScrollCache.clear();
	invalidateGlobalMediaSliceView();

	_provider->restart();

	_reorderState = {};
}

void ListWidget::itemRemoved(not_null<const HistoryItem*> item) {
	// The provider may handle this removal first and stop counting the
	// item as its own (downloads), so the item pointers must be dropped
	// before the membership check, only the sections work depends on it.
	if (_contextItem == item) {
		_contextItem = nullptr;
	}

	if (_reorderState.item && _reorderState.item->getItem() == item) {
		dropReorderState();
	}

	if (isItemLayout(item, _overLayout)) {
		_overLayout = nullptr;
	}
	_dragSelected.remove(item);

	if (_pressState.item == item || _overState.item == item) {
		mouseActionCancel();
	}
	if (_overState.item == item) {
		_overState = {};
	}

	if (const auto i = _selected.find(item); i != _selected.cend()) {
		removeItemSelection(i);
	}

	if (!_provider->isMyItem(item)) {
		return;
	}

	const auto sectionIt = findSectionByItem(item);
	if (sectionIt != _sections.end()
		&& removeItemFromSection(item, sectionIt)) {
		refreshHeightAfterRemoval();
	}
	mouseActionUpdate(_mousePosition);
}

void ListWidget::refreshHeightAfterRemoval() {
	const auto provider = globalMediaProvider();
	const auto globalMediaMusic = provider
		&& (provider->type() == Type::MusicFile);
	if (globalMediaMusic) {
		_globalMediaSliceRefreshInProgress = true;
		_globalMediaSliceView = std::nullopt;
	}
	refreshHeight();
	if (globalMediaMusic) {
		_globalMediaSliceRefreshInProgress = false;
		_globalMediaSliceViewChanges.fire_copy(
			_globalMediaSliceView);
	}
}

void ListWidget::removeLayoutFromSections(not_null<BaseLayout*> layout) {
	// Providers destroy layouts before any sections refresh reaches us,
	// sometimes with only a postponed refresh scheduled (downloads), so
	// the sections must forget the layout right away, otherwise a paint
	// before that refresh would use the destroyed layout.
	const auto item = layout->getItem();
	for (auto i = begin(_sections); i != end(_sections); ++i) {
		if (removeItemFromSection(item, i)) {
			refreshHeightAfterRemoval();
			return;
		}
	}
}

bool ListWidget::removeItemFromSection(
		not_null<const HistoryItem*> item,
		std::vector<Section>::iterator i) {
	if (!i->removeItem(item)) {
		return false;
	}
	if (_reorderState.section == &*i) {
		// The reorder indices into this section just became stale.
		dropReorderState();
	}
	if (i->empty()) {
		if (_reorderState.section) {
			// Erasing shifts the sections the pointer points into.
			dropReorderState();
		}
		_sections.erase(i);
	}
	return true;
}

auto ListWidget::collectSelectedItems() const -> SelectedItems {
	const auto convert = [&](
			not_null<const HistoryItem*> item,
			const SelectionData &selection) {
		auto result = SelectedItem(item->globalId());
		result.canDelete = selection.canDelete;
		result.canForward = selection.canForward;
		result.canToggleStoryPin = selection.canToggleStoryPin;
		result.canUnpinStory = selection.canUnpinStory;
		result.storyInProfile = selection.storyInProfile;
		return result;
	};
	const auto transformation = [&](const auto &item) {
		return convert(item.first, item.second);
	};
	auto items = SelectedItems(_provider->type());
	if (_provider->type() == Type::PhotoVideo
		&& !_controller->storiesPeer()) {
		items.title = [](int count) {
			return tr::lng_media_selected_media(
				tr::now,
				lt_count,
				count,
				Ui::StringWithNumbers::FromString);
		};
	}
	if (hasSelectedItems()) {
		items.list.reserve(_selected.size());
		std::transform(
			_selected.begin(),
			_selected.end(),
			std::back_inserter(items.list),
			transformation);
	}
	if (_controller->storiesPeer() && items.list.size() > 1) {
		// Don't allow forwarding more than one story.
		for (auto &entry : items.list) {
			entry.canForward = false;
		}
	}
	return items;
}

MessageIdsList ListWidget::collectSelectedIds() const {
	return collectSelectedIds(collectSelectedItems());
}

MessageIdsList ListWidget::collectSelectedIds(
		const SelectedItems &items) const {
	const auto session = &_controller->session();
	return ranges::views::all(
		items.list
	) | ranges::views::transform([](auto &&item) {
		return item.globalId;
	}) | ranges::views::filter([&](const GlobalMsgId &globalId) {
		return (globalId.sessionUniqueId == session->uniqueId())
			&& (session->data().message(globalId.itemId) != nullptr);
	}) | ranges::views::transform([](const GlobalMsgId &globalId) {
		return globalId.itemId;
	}) | ranges::to_vector;
}

void ListWidget::pushSelectedItems() {
	_selectedListStream.fire(collectSelectedItems());
}

bool ListWidget::hasSelected() const {
	return !_selected.empty();
}

bool ListWidget::isSelectedItem(
		const SelectedMap::const_iterator &i) const {
	return (i != _selected.end())
		&& (i->second.text == FullSelection);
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
	return hasSelected()
		&& !hasSelectedItems();
}

bool ListWidget::hasSelectedItems() const {
	return isSelectedItem(_selected.cbegin());
}

bool ListWidget::hasCopyRestrictionForSelected() const {
	if (const auto peer = _controller->key().peer()) {
		if (!peer->allowsForwarding()) {
			return true;
		}
	}
	return ranges::any_of(
		_selected,
		[](const auto &entry) {
			const auto item = entry.first;
			return !item->history()->peer->allowsForwarding()
				|| item->forbidsForward();
		});
}

void ListWidget::itemLayoutChanged(
		not_null<const HistoryItem*> item) {
	if (isItemLayout(item, _overLayout)) {
		mouseActionUpdate();
	}
}

void ListWidget::repaintItem(const HistoryItem *item) {
	if (const auto found = findItemByItem(item)) {
		_rowsScrollCache.invalidate(GetLayoutCacheKey(found->layout));
		repaintItem(found->geometry);
	}
}

void ListWidget::repaintItem(const BaseLayout *item) {
	if (item) {
		repaintItem(item->getItem());
	}
}

void ListWidget::repaintItem(not_null<const BaseLayout*> item) {
	repaintItem(item->getItem());
}

void ListWidget::repaintItem(QRect itemGeometry) {
	rtlupdate(itemGeometry);
}

bool ListWidget::isItemLayout(
		not_null<const HistoryItem*> item,
		BaseLayout *layout) const {
	return layout && (layout->getItem() == item);
}

void ListWidget::registerHeavyItem(not_null<const BaseLayout*> item) {
	if (!_heavyLayouts.contains(item)) {
		_heavyLayouts.emplace(item);
		_heavyLayoutsInvalidated = true;
	}
}

void ListWidget::unregisterHeavyItem(not_null<const BaseLayout*> item) {
	const auto i = _heavyLayouts.find(item);
	if (i != _heavyLayouts.end()) {
		_heavyLayouts.erase(i);
		_heavyLayoutsInvalidated = true;
	}
}

bool ListWidget::itemVisible(not_null<const BaseLayout*> item) {
	if (const auto &found = findItemByItem(item->getItem())) {
		const auto geometry = found->geometry;
		return (geometry.top() < _visibleBottom)
			&& (geometry.top() + geometry.height() > _visibleTop);
	}
	return true;
}

not_null<StickerPremiumMark*> ListWidget::hiddenMark() {
	return _hiddenMark.get();
}

QString ListWidget::tooltipText() const {
	if (const auto link = ClickHandler::getActive()) {
		return link->tooltip();
	}
	return QString();
}

QPoint ListWidget::tooltipPos() const {
	return _mousePosition;
}

bool ListWidget::tooltipWindowActive() const {
	return Ui::AppInFocus() && Ui::InFocusChain(window());
}

void ListWidget::openPhoto(not_null<PhotoData*> photo, FullMsgId id) {
	if (_provider->open(id)) {
		return;
	}
	using namespace Data;

	const auto albumId = _controller->storiesAlbumId();
	const auto context = Data::StoriesContext{
		Data::StoriesContextAlbum{ albumId }
	};
	_controller->parentController()->openPhoto(
		photo,
		{ id, topicRootId(), monoforumPeerId(), showDrawButton() },
		_controller->storiesPeer() ? &context : nullptr);
}

void ListWidget::openDocument(
		not_null<DocumentData*> document,
		FullMsgId id,
		bool showInMediaView) {
	if (_provider->open(id)) {
		return;
	}
	const auto albumId = _controller->storiesAlbumId();
	const auto context = Data::StoriesContext{
		Data::StoriesContextAlbum{ albumId }
	};
	_controller->parentController()->openDocument(
		document,
		showInMediaView,
		{ id, topicRootId(), monoforumPeerId(), showDrawButton() },
		_controller->storiesPeer() ? &context : nullptr);
}

bool ListWidget::showDrawButton() const {
	if (const auto topic = _controller->key().topic()) {
		return Data::CanSendAnyOf(topic, Data::FilesSendRestrictions());
	} else if (const auto sublist = _controller->key().sublist()) {
		return Data::CanSendAnyOf(sublist, Data::FilesSendRestrictions());
	} else if (const auto peer = _controller->key().peer()) {
		return Data::CanSendAnyOf(peer, Data::FilesSendRestrictions());
	}
	return false;
}

void ListWidget::trackSession(not_null<Main::Session*> session) {
	if (_trackedSessions.contains(session)) {
		return;
	}
	auto &lifetime = _trackedSessions.emplace(session).first->second;
	subscribeToSession(session, lifetime);
	const auto foreign = (session != &this->session());
	session->account().sessionChanges(
	) | rpl::take(1) | rpl::on_next([=] {
		_trackedSessions.remove(session);
		if (foreign) {
			sessionEnded();
		}
	}, lifetime);
}

void ListWidget::sessionEnded() {
	_contextMenu = nullptr; // closing it updates the mouse state
	_contextItem = nullptr;
	mouseActionCancel();
	_overState = {};
	clearSelected();
}

void ListWidget::markStoryMsgsSelected() {
	const auto now = int(_storyMsgsToMarkSelected.size());
	const auto guard = gsl::finally([&] {
		if (now != int(_storyMsgsToMarkSelected.size())) {
			pushSelectedItems();
		}
	});
	const auto selection = FullSelection;
	for (const auto &section : _sections) {
		for (const auto &entry : section.items()) {
			const auto item = entry->getItem();
			const auto id = item->id;
			const auto i = _storyMsgsToMarkSelected.find(id);
			if (i != end(_storyMsgsToMarkSelected)) {
				ChangeItemSelection(
					_selected,
					item,
					_provider->computeSelectionData(item, selection),
					_selectedLimit);
				repaintItem(item);
				_storyMsgsToMarkSelected.erase(i);
				if (_storyMsgsToMarkSelected.empty()) {
					return;
				}
			}
		}
	}
}

GlobalMedia::Provider *ListWidget::globalMediaProvider() const {
	return dynamic_cast<GlobalMedia::Provider*>(_provider.get());
}

auto ListWidget::computeGlobalMediaSliceView() const
-> std::optional<GlobalMediaSliceView> {
	const auto provider = globalMediaProvider();
	if (!provider || provider->type() != Type::MusicFile) {
		return std::nullopt;
	}
	const auto &snapshot = provider->sliceSnapshot();
	if (!snapshot) {
		return std::nullopt;
	}
	auto result = GlobalMediaSliceView{ .slice = *snapshot };
	if (_sections.size() != 1 || !_sections.front().isOneColumn()) {
		return result;
	}

	const auto count = int(_sections.front().items().size());
	result.rows.reserve(count);
	auto ids = base::flat_set<FullMsgId>();
	const auto &section = _sections.front();
	for (auto i = 0; i != count; ++i) {
		const auto item = section.items()[i];
		const auto position = item->getItem()->position();
		auto geometry = section.findItemDetails(item).geometry;
		geometry.translate(0, section.top());
		if (ids.contains(position.fullId)
			|| (i > 0 && !(result.rows.back().position > position))
			|| geometry.height() <= 0
			|| (i > 0
				&& result.rows.back().geometry.y()
					+ result.rows.back().geometry.height()
					!= geometry.y())) {
			result.rows.clear();
			return result;
		}
		ids.emplace(position.fullId);
		result.rows.push_back({ position, geometry });
	}
	return result;
}

void ListWidget::invalidateGlobalMediaSliceView() {
	const auto provider = globalMediaProvider();
	if (!provider
		|| provider->type() != Type::MusicFile
		|| !_globalMediaSliceView) {
		return;
	}
	_globalMediaSliceView = std::nullopt;
	_globalMediaSliceViewChanges.fire_copy(_globalMediaSliceView);
}

void ListWidget::refreshRows() {
	const auto globalMedia = globalMediaProvider();
	const auto globalMediaMusic = globalMedia
		&& (globalMedia->type() == Type::MusicFile);
	const auto embedded = _globalMediaEmbeddedViewport;
	const auto embeddedGlobalMedia = globalMediaMusic && embedded;
	_globalMediaSliceRefreshInProgress = embeddedGlobalMedia;
	if (embedded) {
		_globalMediaSliceRefreshStarts.fire({});
	}
	saveScrollState();

	_reorderState = {};
	_sections.clear();
	_sections = _provider->fillSections(this);

	if (_controller->isDownloads() && !_sections.empty()) {
		for (const auto &item : _sections.back().items()) {
			trackSession(&item->getItem()->history()->session());
		}
	} else if (!_storyMsgsToMarkSelected.empty()) {
		markStoryMsgsSelected();
	}

	const auto count = _provider->fullCount();
	if (count && *count > kMediaCountForSearch) {
		_controller->setSearchEnabledByContent(true);
	}
	if (!embeddedGlobalMedia) {
		_fullCountUpdates.fire_copy(count);
	}

	resizeToWidth(width());
	_globalMediaSliceView = globalMediaMusic
		? computeGlobalMediaSliceView()
		: std::nullopt;
	restoreScrollState();
	if (embeddedGlobalMedia) {
		_fullCountUpdates.fire_copy(count);
	}
	if (globalMediaMusic) {
		_globalMediaSliceViewChanges.fire_copy(_globalMediaSliceView);
	}
	if (embeddedGlobalMedia) {
		_globalMediaSliceRefreshInProgress = false;
		_checkMoveToOtherViewer.call();
	}
	mouseActionUpdate();
	update();
}

bool ListWidget::preventAutoHide() const {
	return (_contextMenu != nullptr) || (_actionBoxWeak != nullptr);
}

void ListWidget::saveState(not_null<Memento*> memento) {
	_provider->saveState(memento, countScrollState());
	_trackedSessions.clear();
}

void ListWidget::restoreState(not_null<Memento*> memento) {
	_provider->restoreState(memento, [&](ListScrollTopState state) {
		_scrollTopState = state;
	});
}

int ListWidget::resizeGetHeight(int newWidth) {
	if (newWidth > 0) {
		const auto gridSize = _zoom->minGridSize();
		for (auto &section : _sections) {
			section.setCanReorder(canReorder());
			section.setMinGridSize(gridSize);
			section.resizeToWidth(newWidth);
		}
	}
	return recountHeight();
}

auto ListWidget::findSectionAndItem(QPoint point) const
		-> std::pair<std::vector<Section>::const_iterator, FoundItem> {
	Expects(!_sections.empty());

	auto sectionIt = findSectionAfterTop(point.y());
	if (sectionIt == _sections.end()) {
		--sectionIt;
	}
	const auto shift = QPoint(0, sectionIt->top());
	return {
		sectionIt,
		foundItemInSection(
			sectionIt->findItemByPoint(point - shift),
			*sectionIt)
	};
}

auto ListWidget::findItemByPoint(QPoint point) const -> FoundItem {
	return findSectionAndItem(point).second;
}

auto ListWidget::findItemByPointWithSection(QPoint point) const
		-> ListFoundItemWithSection {
	const auto [sectionIt, item] = findSectionAndItem(point);
	return { item, &(*sectionIt) };
}

auto ListWidget::findItemByItem(const HistoryItem *item)
-> std::optional<FoundItem> {
	if (!item || !_provider->isPossiblyMyItem(item)) {
		return std::nullopt;
	}
	const auto sectionIt = findSectionByItem(item);
	if (sectionIt != _sections.end()) {
		if (const auto found = sectionIt->findItemByItem(item)) {
			return foundItemInSection(*found, *sectionIt);
		}
	}
	return std::nullopt;
}

auto ListWidget::findItemDetails(not_null<BaseLayout*> item)
 -> FoundItem {
	const auto sectionIt = findSectionByItem(item->getItem());
	Assert(sectionIt != _sections.end());
	return foundItemInSection(sectionIt->findItemDetails(item), *sectionIt);
}

auto ListWidget::foundItemInSection(
	const FoundItem &item,
	const Section &section) const
-> FoundItem {
	return {
		item.layout,
		item.geometry.translated(0, section.top()),
		item.exact,
	};
}

void ListWidget::visibleTopBottomUpdated(
		int visibleTop,
		int visibleBottom) {
	if (_visibleTop != visibleTop || _visibleBottom != visibleBottom) {
		_rowsScrollCache.markScrolling();
	}
	_visibleTop = visibleTop;
	_visibleBottom = visibleBottom;

	checkMoveToOtherViewer();
	clearHeavyItems();

	if (_dateBadge->enabled) {
		const auto badgeTop = _visibleTop + _topOverlayHeight;
		updateDateBadgeFor(badgeTop);
		if (badgeTop <= 0) {
			if (_dateBadge->shown) {
				scrollDateHide();
			} else {
				update(_dateBadge->rect);
			}
		} else {
			_dateBadge->check.call();
		}
	}

	session().data().itemVisibilitiesUpdated();
}

void ListWidget::updateDateBadgeFor(int top) {
	if (_sections.empty()) {
		return;
	}
	const auto layout = findItemByPoint({ st::infoMediaSkip, top }).layout;
	const auto rectHeight = st::msgServiceMargin.top()
		+ st::msgServicePadding.top()
		+ st::msgServiceFont->height
		+ st::msgServicePadding.bottom();

	_dateBadge->text = ItemDateText(layout->getItem(), false);
	_dateBadge->textWidth = st::msgServiceFont->width(_dateBadge->text);
	_dateBadge->rect = QRect(0, top, width(), rectHeight);
}

void ListWidget::scrollDateCheck() {
	if (!_dateBadge->shown) {
		toggleScrollDateShown();
	}
	_dateBadge->hideTimer.callOnce(st::infoScrollDateHideTimeout);
}

void ListWidget::scrollDateHide() {
	if (_dateBadge->shown) {
		toggleScrollDateShown();
	}
}

void ListWidget::toggleScrollDateShown() {
	_dateBadge->shown = !_dateBadge->shown;
	_dateBadge->opacity.start(
		[=] { update(_dateBadge->rect); },
		_dateBadge->shown ? 0. : 1.,
		_dateBadge->shown ? 1. : 0.,
		st::infoDateFadeDuration);
}

void ListWidget::checkMoveToOtherViewer() {
	if (!_preloadEnabled || _globalMediaSliceRefreshInProgress) {
		return;
	}
	const auto visibleHeight = std::max(
		_visibleBottom - _visibleTop,
		_externalViewportHeight);
	if (width() <= 0
		|| visibleHeight <= 0
		|| _sections.empty()
		|| _scrollTopState.item) {
		return;
	}

	const auto topItem = findItemByPoint({ st::infoMediaSkip, _visibleTop });
	const auto bottomItem = findItemByPoint({ st::infoMediaSkip, _visibleBottom });

	const auto preloadBefore = kPreloadIfLessThanScreens * visibleHeight;
	const auto preloadTop = (_visibleTop < preloadBefore);
	const auto preloadBottom = (height() - _visibleBottom < preloadBefore);

	_provider->checkPreload(
		{ width(), visibleHeight },
		topItem.layout,
		bottomItem.layout,
		preloadTop,
		preloadBottom);
}

void ListWidget::clearHeavyItems() {
	const auto visibleHeight = _visibleBottom - _visibleTop;
	if (!visibleHeight) {
		return;
	}
	_heavyLayoutsInvalidated = false;
	const auto above = _visibleTop - visibleHeight;
	const auto below = _visibleBottom + visibleHeight;
	for (auto i = _heavyLayouts.begin(); i != _heavyLayouts.end();) {
		const auto item = const_cast<BaseLayout*>(i->get());
		const auto rect = findItemDetails(item).geometry;
		if (rect.top() + rect.height() <= above || rect.top() >= below) {
			i = _heavyLayouts.erase(i);
			item->clearHeavyPart();
			if (_heavyLayoutsInvalidated) {
				break;
			}
		} else {
			++i;
		}
	}
	if (_heavyLayoutsInvalidated) {
		clearHeavyItems();
	}
}

ListScrollTopState ListWidget::countScrollState() const {
	return countScrollState({ st::infoMediaSkip, _visibleTop });
}

ListScrollTopState ListWidget::countScrollState(QPoint anchor) const {
	const auto stickToTop = _globalMediaEmbeddedViewport
		|| !_externalViewportHeight
		|| !_provider->anchorWhileAtTop();
	if (_sections.empty() || (_visibleTop <= 0 && stickToTop)) {
		return {};
	}
	const auto anchorItem = findItemByPoint(anchor);
	const auto item = anchorItem.layout->getItem();
	return {
		.position = _provider->scrollTopStatePosition(item),
		.item = item,
		.shift = _visibleTop - anchorItem.geometry.y(),
	};
}

void ListWidget::saveScrollState() {
	if (!_scrollTopState.item) {
		_scrollTopState = countScrollState();
	}
}

void ListWidget::restoreScrollState() {
	if (_sections.empty() || !_scrollTopState.position) {
		return;
	}
	_scrollTopState.item = _provider->scrollTopStateItem(_scrollTopState);
	if (!_scrollTopState.item) {
		return;
	}
	auto sectionIt = findSectionByItem(_scrollTopState.item);
	if (sectionIt == _sections.end()) {
		--sectionIt;
	}
	const auto found = sectionIt->findItemByItem(_scrollTopState.item);
	if (!found) {
		return;
	}
	const auto item = foundItemInSection(*found, *sectionIt);
	const auto newVisibleTop = item.geometry.y() + _scrollTopState.shift;
	if (_visibleTop != newVisibleTop
		|| _globalMediaSliceRefreshInProgress) {
		_scrollToRequests.fire_copy(newVisibleTop);
	}
	_scrollTopState = ListScrollTopState();
}

bool ListWidget::keepPhotoMediaLoaded() {
	return _zoom->isZoomable();
}

void ListWidget::zoomIn() {
	_zoom->zoomIn();
}

void ListWidget::zoomOut() {
	_zoom->zoomOut();
}

bool ListWidget::canZoomIn() const {
	return _zoom->canZoomIn();
}

bool ListWidget::canZoomOut() const {
	return _zoom->canZoomOut();
}

bool ListWidget::processZoomWheel(not_null<QWheelEvent*> e) {
	return _zoom->processWheel(e);
}

MsgId ListWidget::topicRootId() const {
	const auto topic = _controller->key().topic();
	return topic ? topic->rootId() : MsgId(0);
}

PeerId ListWidget::monoforumPeerId() const {
	const auto sublist = _controller->key().sublist();
	return sublist ? sublist->sublistPeer()->id : PeerId(0);
}

QMargins ListWidget::padding() const {
	return st::infoMediaMargin;
}

bool ListWidget::eventHook(QEvent *e) {
	if (e->type() == QEvent::NativeGesture) {
		const auto gesture = static_cast<QNativeGestureEvent*>(e);
		if (_zoom->handleNativeGesture(gesture)) {
			return true;
		}
	}
	return RpWidget::eventHook(e);
}

void ListWidget::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);

	if (_zoom->paint(p)) {
		return;
	}

	const auto outerWidth = width();
	const auto clip = e->rect();
	const auto ms = crl::now();
	const auto fromSectionIt = findSectionAfterTop(clip.y());
	const auto tillSectionIt = findSectionAfterBottom(
		fromSectionIt,
		clip.y() + clip.height());
	const auto window = _controller->parentController();
	const auto paused = window->isGifPausedAtLeastFor(
		Window::GifPauseReason::Layer);
	const auto selecting = hasSelectedItems() || _storiesAddToAlbumId;
	const auto paintContext = Overview::Layout::PaintContext(ms, selecting, paused);
	auto context = ListContext{
		paintContext,
		&_selected,
		&_dragSelected,
		_dragSelectAction
	};
	context.scrollCache = &_rowsScrollCache;
	context.hoveredItem = _overLayout;
	context.bg = _controller->listBackground();
	if (_mouseAction == MouseAction::Reordering && _reorderState.item) {
		context.draggedItem = _reorderState.item;
	}
	for (auto it = fromSectionIt; it != tillSectionIt; ++it) {
		const auto top = it->top();
		p.translate(0, top);
		it->paint(p, context, clip.translated(0, -top), outerWidth);
		p.translate(0, -top);
	}
	if (fromSectionIt != _sections.end()) {
		fromSectionIt->paintFloatingHeader(p, _visibleTop, outerWidth);
	}

	if (_mouseAction == MouseAction::Reordering && _reorderState.item) {
		const auto o = ScopedPainterOpacity(p, 0.8);
		p.translate(_reorderState.currentPos);
		const auto isOneColumn = _reorderState.section
			&& _reorderState.section->isOneColumn();
		_reorderState.item->paint(
			p,
			QRect(
				0,
				0,
				_reorderState.item->maxWidth(),
				_reorderState.item->minHeight()),
			isOneColumn ? TextSelection{} : FullSelection,
			&context.layoutContext);

		if (isOneColumn) {
			st::stickersReorderIcon.paint(
				p,
				width()
					- _reorderState.section->oneColumnRightPadding() * 2,
				(_reorderState.item->minHeight()
					- st::stickersReorderIcon.height()) / 2,
				outerWidth);
		}
		p.translate(-_reorderState.currentPos);
	}

	if (_dateBadge->enabled && clip.intersects(_dateBadge->rect)) {
		const auto scrollDateOpacity
			= _dateBadge->opacity.value(_dateBadge->shown ? 1. : 0.);
		if (scrollDateOpacity > 0.) {
			p.setOpacity(scrollDateOpacity);
			if (_dateBadge->corners.p[0].isNull()) {
				_dateBadge->corners = Ui::PrepareCornerPixmaps(
					Ui::HistoryServiceMsgRadius(),
					st::roundedBg);
			}
			HistoryView::ServiceMessagePainter::PaintDate(
				p,
				st::roundedBg,
				_dateBadge->corners,
				st::roundedFg,
				_dateBadge->text,
				_dateBadge->textWidth,
				_visibleTop + _topOverlayHeight,
				outerWidth,
				false);
		}
	}
}

void ListWidget::mousePressEvent(QMouseEvent *e) {
	if (_contextMenu) {
		e->accept();
		return; // ignore mouse press, that was hiding context menu
	}
	mouseActionStart(e->globalPosition().toPoint(), e->button());
}

void ListWidget::mouseMoveEvent(QMouseEvent *e) {
	const auto buttonsPressed = (e->buttons() & (Qt::LeftButton | Qt::MiddleButton));
	if (!buttonsPressed && _mouseAction != MouseAction::None) {
		mouseReleaseEvent(e);
	}
	mouseActionUpdate(e->globalPosition().toPoint());
}

void ListWidget::mouseReleaseEvent(QMouseEvent *e) {
	mouseActionFinish(e->globalPosition().toPoint(), e->button());
	if (!rect().contains(e->pos())) {
		leaveEvent(e);
	}
}

void ListWidget::mouseDoubleClickEvent(QMouseEvent *e) {
	mouseActionStart(e->globalPosition().toPoint(), e->button());
	trySwitchToWordSelection();
}

void ListWidget::showContextMenu(
		QContextMenuEvent *e,
		ContextMenuSource source) {
	if (_storiesAddToAlbumId) {
		return;
	}
	if (_contextMenu) {
		_contextMenu = nullptr;
		repaintItem(_contextItem);
	}
	if (e->reason() == QContextMenuEvent::Mouse) {
		mouseActionUpdate(e->globalPos());
	}

	const auto item = _overState.item;
	if (!item || !_overState.inside) {
		return;
	}
	_contextItem = item;
	if (_contextMenuFactory) {
		_contextMenu = base::make_unique_q<Ui::PopupMenu>(
			this,
			st::popupMenuWithIcons);
		_contextMenuFactory(_contextMenu.get(), item);
		if (_contextMenu->empty()) {
			_contextMenu = nullptr;
		} else {
			_contextMenu->popup(e->globalPos());
		}
		return;
	}
	const auto globalId = item->globalId();

	enum class SelectionState {
		NoSelectedItems,
		NotOverSelectedItems,
		OverSelectedItems,
		NotOverSelectedText,
		OverSelectedText,
	};
	auto overSelected = SelectionState::NoSelectedItems;
	if (source == ContextMenuSource::Touch) {
		if (hasSelectedItems()) {
			overSelected = SelectionState::OverSelectedItems;
		} else if (hasSelectedText()) {
			overSelected = SelectionState::OverSelectedItems;
		}
	} else if (hasSelectedText()) {
		// #TODO text selection
	} else if (hasSelectedItems() && !_selectOnClick) {
		auto it = _selected.find(_overState.item);
		if (isSelectedItem(it) && _overState.inside) {
			overSelected = SelectionState::OverSelectedItems;
		} else {
			overSelected = SelectionState::NotOverSelectedItems;
		}
	}

	const auto canDeleteAll = [&] {
		return ranges::none_of(_selected, [](auto &&item) {
			return !item.second.canDelete;
		});
	};
	const auto canForwardAll = [&] {
		return ranges::none_of(_selected, [](auto &&item) {
			return !item.second.canForward;
		}) && (!_controller->key().storiesPeer() || _selected.size() == 1);
	};
	const auto canToggleStoryPinAll = [&] {
		return ranges::none_of(_selected, [](auto &&item) {
			return !item.second.canToggleStoryPin;
		});
	};
	const auto allInProfile = [&] {
		return ranges::all_of(_selected, [](auto &&item) {
			return item.second.storyInProfile;
		});
	};
	const auto canUnpinStoryAll = [&] {
		return ranges::any_of(_selected, [](auto &&item) {
			return item.second.canUnpinStory;
		});
	};

	const auto link = ClickHandler::getActive();

	_contextMenu = base::make_unique_q<Ui::PopupMenu>(
		this,
		st::popupMenuWithIcons);
	if (overSelected == SelectionState::NoSelectedItems) {
		if (item->isHistoryEntry()) {
			_contextMenu->addAction(
				tr::lng_context_to_msg(tr::now),
				crl::guard(this, [=] {
					if (const auto item = MessageByGlobalId(globalId)) {
						_controller->notifyJumpToMessage();
						JumpToMessageClickHandler(item)->onClick({});
					}
				}),
				&st::menuIconShowInChat);
		}

		const auto lnkPhoto = link
			? reinterpret_cast<PhotoData*>(
				link->property(kPhotoLinkMediaProperty).toULongLong())
			: nullptr;
		const auto lnkDocument = link
			? reinterpret_cast<DocumentData*>(
				link->property(kDocumentLinkMediaProperty).toULongLong())
			: nullptr;
		const auto rowDocument = _overLayout
			? _overLayout->getDocument()
			: nullptr;
		const auto document = rowDocument ? rowDocument : lnkDocument;
		using ExternalState = Data::DownloadManager::ExternalLoadingState;
		const auto externalState = _controller->isDownloads()
			? Core::App().downloadManager().loadingExternalState(item)
			: std::optional<ExternalState>();
		if (externalState && !externalState->done) {
			_contextMenu->addAction(
				tr::lng_context_cancel_download(tr::now),
				[globalId] {
					if (const auto item = MessageByGlobalId(globalId)) {
						Core::App().downloadManager().cancelLoadingExternal(
							item);
					}
				},
				&st::menuIconCancel);
		} else if (document) {
			if (document->loading()) {
				_contextMenu->addAction(
					tr::lng_context_cancel_download(tr::now),
					[document] {
						document->cancel();
					},
					&st::menuIconCancel);
			} else {
				const auto filepath = _provider->showInFolderPath(
					item,
					document);
				if (!filepath.isEmpty()) {
					const auto handler = base::fn_delayed(
						st::defaultDropdownMenu.menu.ripple.hideDuration,
						this,
						[filepath] {
							File::ShowInFolder(filepath);
						});
					_contextMenu->addAction(
						(Platform::IsMac()
							? tr::lng_context_show_in_finder(tr::now)
							: tr::lng_context_show_in_folder(tr::now)),
						std::move(handler),
						&st::menuIconShowInFolder);
				}
				if (_provider->allowSaveFileAs(item, document)) {
					HistoryView::AddSaveDocumentAction(
						Ui::Menu::CreateAddActionCallback(_contextMenu),
						item,
						document,
						_controller->parentController());
				}
			}
		} else if (link && !lnkPhoto) {
			const auto actionText = link->copyToClipboardContextItemText();
			if (!actionText.isEmpty()) {
				_contextMenu->addAction(
					actionText,
					[text = link->copyToClipboardText()] {
						QGuiApplication::clipboard()->setText(text);
					},
					&st::menuIconCopy);
			}
		}
	}
	if (overSelected == SelectionState::OverSelectedItems) {
		if (canToggleStoryPinAll()) {
			const auto toProfile = !allInProfile();
			_contextMenu->addAction(
				(toProfile
					? tr::lng_mediaview_save_to_profile
					: tr::lng_archived_add)(tr::now),
				crl::guard(this, [=] {
					toggleStoryInProfileSelected(toProfile);
				}),
				(toProfile
					? &st::menuIconStoriesSave
					: &st::menuIconStoriesArchive));
			if (!toProfile) {
				const auto unpin = canUnpinStoryAll();
				_contextMenu->addAction(
					(unpin
						? tr::lng_context_unpin_from_top
						: tr::lng_context_pin_to_top)(tr::now),
					crl::guard(
						this,
						[this] { toggleStoryPinSelected(); }),
					(unpin ? &st::menuIconUnpin : &st::menuIconPin));
			}
		}
		if (canForwardAll()) {
			_contextMenu->addAction(
				tr::lng_context_forward_selected(tr::now),
				crl::guard(this, [this] {
					forwardSelected();
				}),
				&st::menuIconForward);
		}
		if (canDeleteAll()) {
			_contextMenu->addAction(
				(_controller->isDownloads()
					? tr::lng_context_delete_from_disk(tr::now)
					: tr::lng_context_delete_selected(tr::now)),
				crl::guard(this, [this] {
					deleteSelected();
				}),
				&st::menuIconDelete);
		}
		if (hasSelectedItems()
			&& _provider->allowSaveSelected()
			&& !hasCopyRestrictionForSelected()) {
			auto items = std::vector<not_null<HistoryItem*>>();
			items.reserve(_selected.size());
			const auto owner = &_controller->session().data();
			for (const auto &[selected, data] : _selected) {
				if (&selected->history()->session()
					== &_controller->session()) {
					if (const auto live = owner->message(
							selected->fullId())) {
						items.emplace_back(live);
					}
				}
			}
			if (items.size() == _selected.size()) {
				ranges::sort(
					items,
					[&](
							not_null<HistoryItem*> a,
							not_null<HistoryItem*> b) {
						return (a != b) && _provider->isAfter(b, a);
					});
				Menu::AddDownloadFilesAction(
					_contextMenu,
					_controller->parentController(),
					items,
					crl::guard(this, [this] { clearSelected(); }));
			}
		}
		_contextMenu->addAction(
			tr::lng_context_clear_selection(tr::now),
			crl::guard(this, [this] {
				clearSelected();
			}),
			&st::menuIconSelect);
	} else {
		if (overSelected != SelectionState::NotOverSelectedItems) {
			const auto selectionData = _provider->computeSelectionData(
				item,
				FullSelection);
			if (selectionData.canToggleStoryPin) {
				const auto toProfile = !selectionData.storyInProfile;
				_contextMenu->addAction(
					(toProfile
						? tr::lng_mediaview_save_to_profile
						: tr::lng_mediaview_archive_story)(tr::now),
					crl::guard(this, [=] {
						toggleStoryInProfile(
							{ 1, globalId.itemId },
							toProfile);
					}),
					(toProfile
						? &st::menuIconStoriesSave
						: &st::menuIconStoriesArchive));
				if (!toProfile) {
					const auto unpin = selectionData.canUnpinStory;
					_contextMenu->addAction(
						(unpin
							? tr::lng_context_unpin_from_top
							: tr::lng_context_pin_to_top)(tr::now),
						crl::guard(this, [=] { toggleStoryPin(
							{ 1, globalId.itemId },
							!unpin); }),
						(unpin ? &st::menuIconUnpin : &st::menuIconPin));
				}
			}
			HistoryView::AddPostLinkAction(
				_contextMenu.get(),
				_controller->parentController(),
				item,
				HistoryView::Context::History);
			if (selectionData.canForward) {
				_contextMenu->addAction(
					tr::lng_context_forward_msg(tr::now),
					crl::guard(this, [=] { forwardItem(globalId); }),
					&st::menuIconForward);
			}
			if (selectionData.canDelete) {
				if (_controller->isDownloads()) {
					_contextMenu->addAction(
						tr::lng_context_delete_from_disk(tr::now),
						crl::guard(this, [=] { deleteItem(globalId); }),
						&st::menuIconDelete);
				} else {
					_contextMenu->addAction(Ui::DeleteMessageContextAction(
						_contextMenu->menu(),
						crl::guard(this, [=] { deleteItem(globalId); }),
						item->ttlDestroyAt(),
						[=] { _contextMenu = nullptr; }));
				}
			}
		}
		if (const auto peer = _controller->key().storiesPeer()) {
			if (!peer->isSelf() && IsStoryMsgId(globalId.itemId.msg)) {
				const auto storyId = FullStoryId{
					globalId.itemId.peer,
					StoryIdFromMsgId(globalId.itemId.msg),
				};
				const auto albumId = _controller->storiesAlbumId();
				::Media::Stories::AddStealthModeMenu(
					Ui::Menu::CreateAddActionCallback(_contextMenu),
					peer,
					_controller->parentController(),
					crl::guard(this, [=] {
						_controller->parentController()->openPeerStory(
							peer,
							storyId.story,
							{ Data::StoriesContextAlbum{ albumId } });
					}));
				_contextMenu->addAction(
					tr::lng_profile_report(tr::now),
					[=] { ::Media::Stories::ReportRequested(
						_controller->uiShow(),
						storyId); },
					&st::menuIconReport);
			}
		}
		if (_selectOnClick || !_provider->hasSelectRestriction()) {
			if (isSelectedItem(_selected.find(item))) {
				_contextMenu->addAction(
					tr::lng_context_deselect_msg(tr::now),
					crl::guard(this, [=] {
						if (const auto item = MessageByGlobalId(globalId)) {
							const auto i = _selected.find(item);
							if (isSelectedItem(i)) {
								removeItemSelection(i);
								repaintItem(item);
							}
						}
					}),
					&st::menuIconSelect);
			} else {
				_contextMenu->addAction(
					tr::lng_context_select_msg(tr::now),
					crl::guard(this, [=] {
						if (hasSelectedText()) {
							clearSelected();
						} else if (_selected.size() == _selectedLimit) {
							return;
						} else if (_selected.empty()) {
							update();
						}
						applyItemSelection(
							MessageByGlobalId(globalId),
							FullSelection);
					}),
					&st::menuIconSelect);
			}
		}
	}

	if (_contextMenu->empty()) {
		_contextMenu = nullptr;
		return;
	}
	_contextMenu->setDestroyedCallback(crl::guard(
		this,
		[=] {
			mouseActionUpdate(QCursor::pos());
			repaintItem(MessageByGlobalId(globalId));
			_checkForHide.fire({});
		}));
	_contextMenu->popup(e->globalPos());
	e->accept();
}

void ListWidget::contextMenuEvent(QContextMenuEvent *e) {
	showContextMenu(
		e,
		(e->reason() == QContextMenuEvent::Mouse)
			? ContextMenuSource::Mouse
			: ContextMenuSource::Other);
}

void ListWidget::forwardSelected() {
	if (auto items = collectSelectedIds(); !items.empty()) {
		forwardItems(std::move(items));
	}
}

void ListWidget::forwardItem(GlobalMsgId globalId) {
	const auto session = &_controller->session();
	if (globalId.sessionUniqueId == session->uniqueId()) {
		if (const auto item = session->data().message(globalId.itemId)) {
			forwardItems({ 1, item->fullId() });
		}
	}
}

void ListWidget::forwardItems(MessageIdsList &&items) {
	if (_controller->storiesPeer()) {
		if (items.size() == 1 && IsStoryMsgId(items.front().msg)) {
			const auto id = items.front();
			_controller->parentController()->show(
				::Media::Stories::PrepareShareBox(
					_controller->parentController()->uiShow(),
					{ id.peer, StoryIdFromMsgId(id.msg) }));
		}
	} else {
		const auto callback = [weak = base::make_weak(this)] {
			if (const auto strong = weak.get()) {
				strong->clearSelected();
			}
		};
		setActionBoxWeak(Window::ShowForwardMessagesBox(
			_controller,
			std::move(items),
			std::move(callback)));
	}
}

void ListWidget::deleteSelected() {
	deleteItems(collectSelectedItems(), crl::guard(this, [=]{
		clearSelected();
	}));
}

void ListWidget::toggleStoryInProfileSelected(bool toProfile) {
	toggleStoryInProfile(
		collectSelectedIds(),
		toProfile,
		crl::guard(this, [=] { clearSelected(); }));
}

void ListWidget::toggleStoryPinSelected() {
	const auto items = collectSelectedItems();
	const auto pin = ranges::none_of(
		items.list,
		&SelectedItem::canUnpinStory);
	toggleStoryPin(collectSelectedIds(items), pin, crl::guard(this, [=] {
		clearSelected();
	}));
}

void ListWidget::toggleStoryInProfile(
		MessageIdsList &&items,
		bool toProfile,
		Fn<void()> confirmed) {
	auto list = std::vector<FullStoryId>();
	for (const auto &id : items) {
		if (IsStoryMsgId(id.msg)) {
			list.push_back({ id.peer, StoryIdFromMsgId(id.msg) });
		}
	}
	if (list.empty()) {
		return;
	}
	const auto channel = peerIsChannel(list.front().peer);
	const auto count = int(list.size());
	const auto controller = _controller->parentController();
	const auto sure = [=](Fn<void()> close) {
		using namespace ::Media::Stories;
		ToggleInProfileWithUndo(
			&controller->session(),
			list,
			toProfile,
			controller->uiShow()->toastParent());
		close();
		if (confirmed) {
			confirmed();
		}
	};
	const auto onePhrase = toProfile
		? (channel
			? tr::lng_stories_channel_save_sure
			: tr::lng_stories_save_sure)
		: (channel
			? tr::lng_stories_channel_archive_sure
			: tr::lng_stories_archive_sure);
	const auto manyPhrase = toProfile
		? (channel
			? tr::lng_stories_channel_save_sure_many
			: tr::lng_stories_save_sure_many)
		: (channel
			? tr::lng_stories_channel_archive_sure_many
			: tr::lng_stories_archive_sure_many);
	controller->show(Ui::MakeConfirmBox({
		.text = (count == 1
			? onePhrase()
			: manyPhrase(lt_count, rpl::single(count) | tr::to_count())),
		.confirmed = sure,
		.confirmText = tr::lng_box_ok(),
	}));
}

void ListWidget::toggleStoryPin(
		MessageIdsList &&items,
		bool pin,
		Fn<void()> confirmed) {
	auto list = std::vector<FullStoryId>();
	for (const auto &id : items) {
		if (IsStoryMsgId(id.msg)) {
			list.push_back({ id.peer, StoryIdFromMsgId(id.msg) });
		}
	}
	if (list.empty()) {
		return;
	}
	const auto channel = peerIsChannel(list.front().peer);
	const auto count = int(list.size());
	const auto controller = _controller;
	const auto stories = &controller->session().data().stories();
	if (stories->canTogglePinnedList(list, pin)) {
		using namespace ::Media::Stories;
		stories->togglePinnedList(list, pin);
		controller->showToast(PrepareTogglePinToast(channel, count, pin));
		if (confirmed) {
			confirmed();
		}
	} else {
		const auto limit = stories->maxPinnedCount();
		controller->showToast(
			tr::lng_mediaview_pin_limit(tr::now, lt_count, limit));
	}
}

void ListWidget::deleteItem(GlobalMsgId globalId) {
	if (const auto item = MessageByGlobalId(globalId)) {
		auto items = SelectedItems(_provider->type());
		items.list.push_back(SelectedItem(item->globalId()));
		const auto selectionData = _provider->computeSelectionData(
			item,
			FullSelection);
		items.list.back().canDelete = selectionData.canDelete;
		deleteItems(std::move(items));
	}
}

void ListWidget::deleteItems(SelectedItems &&items, Fn<void()> confirmed) {
	const auto window = _controller->parentController();
	if (items.list.empty()) {
		return;
	} else if (_controller->isDownloads()) {
		const auto count = items.list.size();
		const auto allInCloud = ranges::all_of(items.list, [](
				const SelectedItem &entry) {
			const auto item = MessageByGlobalId(entry.globalId);
			return item && item->isHistoryEntry();
		});
		const auto phrase = (count == 1)
			? tr::lng_downloads_delete_sure_one(tr::now)
			: tr::lng_downloads_delete_sure(tr::now, lt_count, count);
		const auto added = !allInCloud
			? QString()
			: (count == 1
				? tr::lng_downloads_delete_in_cloud_one(tr::now)
				: tr::lng_downloads_delete_in_cloud(tr::now));
		const auto deleteSure = [=](Fn<void()> close) {
			Ui::PostponeCall(std::move(close));
			const auto ids = ranges::views::all(
				items.list
			) | ranges::views::transform([](const SelectedItem &item) {
				return item.globalId;
			}) | ranges::to_vector;
			Core::App().downloadManager().deleteFiles(ids);
			if (confirmed) {
				confirmed();
			}
		};
		setActionBoxWeak(window->show(Ui::MakeConfirmBox({
			.text = phrase + (added.isEmpty() ? QString() : "\n\n" + added),
			.confirmed = deleteSure,
			.confirmText = tr::lng_box_delete(tr::now),
			.confirmStyle = &st::attentionBoxButton,
		})));
	} else if (_controller->storiesPeer()) {
		auto list = std::vector<FullStoryId>();
		for (const auto &item : items.list) {
			const auto id = item.globalId.itemId;
			if (IsStoryMsgId(id.msg)) {
				list.push_back({ id.peer, StoryIdFromMsgId(id.msg) });
			}
		}
		const auto session = &_controller->session();
		const auto sure = [=](Fn<void()> close) {
			session->data().stories().deleteList(list);
			close();
			if (confirmed) {
				confirmed();
			}
		};
		const auto count = int(list.size());
		window->show(Ui::MakeConfirmBox({
			.text = (count == 1
				? tr::lng_stories_delete_one_sure()
				: tr::lng_stories_delete_sure(
					lt_count,
					rpl::single(count) | tr::to_count())),
			.confirmed = sure,
			.confirmText = tr::lng_selected_delete(),
			.confirmStyle = &st::attentionBoxButton,
		}));
	} else if (auto list = collectSelectedIds(items); !list.empty()) {
		auto box = Box<DeleteMessagesBox>(
			&_controller->session(),
			std::move(list));
		box->setUndoParent(window->uiShow()->toastParent());
		const auto weak = box.data();
		window->show(std::move(box));
		setActionBoxWeak(weak);
		if (confirmed) {
			weak->setDeleteConfirmedCallback(std::move(confirmed));
		}
	}
}

void ListWidget::setActionBoxWeak(base::weak_qptr<Ui::BoxContent> box) {
	if ((_actionBoxWeak = box)) {
		_actionBoxWeakLifetime = _actionBoxWeak->alive(
		) | rpl::on_done([weak = base::make_weak(this)]{
			if (weak) {
				weak->_checkForHide.fire({});
			}
		});
	}
}

void ListWidget::trySwitchToWordSelection() {
	const auto selectingSome = (_mouseAction == MouseAction::Selecting)
		&& hasSelectedText();
	const auto willSelectSome = (_mouseAction == MouseAction::None)
		&& !hasSelectedItems();
	const auto checkSwitchToWordSelection = _overLayout
		&& (_mouseSelectType == TextSelectType::Letters)
		&& (selectingSome || willSelectSome);
	if (checkSwitchToWordSelection) {
		switchToWordSelection();
	}
}

void ListWidget::switchToWordSelection() {
	Expects(_overLayout != nullptr);

	StateRequest request;
	request.flags |= Ui::Text::StateRequest::Flag::LookupSymbol;
	auto dragState = _overLayout->getState(_pressState.cursor, request);
	if (dragState.cursor != CursorState::Text) {
		return;
	}
	_mouseTextSymbol = dragState.symbol;
	_mouseSelectType = TextSelectType::Words;
	if (_mouseAction == MouseAction::None) {
		_mouseAction = MouseAction::Selecting;
		clearSelected();
		const auto selStatus = TextSelection {
			dragState.symbol,
			dragState.symbol
		};
		applyItemSelection(_overState.item, selStatus);
	}
	mouseActionUpdate();

	_trippleClickPoint = _mousePosition;
	_trippleClickStartTime = crl::now();
}

void ListWidget::applyItemSelection(
		HistoryItem *item,
		TextSelection selection) {
	if (item
		&& ChangeItemSelection(
			_selected,
			item,
			_provider->computeSelectionData(item, selection),
			_selectedLimit)) {
		repaintItem(item);
		pushSelectedItems();
	}
}

void ListWidget::toggleItemSelection(not_null<HistoryItem*> item) {
	const auto it = _selected.find(item);
	if (it == _selected.cend()) {
		applyItemSelection(item, FullSelection);
	} else {
		removeItemSelection(it);
	}
}

bool ListWidget::isItemUnderPressSelected() const {
	return itemUnderPressSelection() != _selected.end();
}

auto ListWidget::itemUnderPressSelection() -> SelectedMap::iterator {
	return (_pressState.item && _pressState.inside)
		? _selected.find(_pressState.item)
		: _selected.end();
}

auto ListWidget::itemUnderPressSelection() const
-> SelectedMap::const_iterator {
	return (_pressState.item && _pressState.inside)
		? _selected.find(_pressState.item)
		: _selected.end();
}

bool ListWidget::requiredToStartDragging(
		not_null<BaseLayout*> layout) const {
	if (_mouseCursorState == CursorState::Date) {
		return true;
	}
//	return dynamic_cast<Sticker*>(layout->getMedia());
	return false;
}

bool ListWidget::isPressInSelectedText(TextState state) const {
	if (state.cursor != CursorState::Text) {
		return false;
	}
	if (!hasSelectedText()
		|| !isItemUnderPressSelected()) {
		return false;
	}
	const auto pressedSelection = itemUnderPressSelection();
	const auto from = pressedSelection->second.text.from;
	const auto to = pressedSelection->second.text.to;
	return (state.symbol >= from && state.symbol < to);
}

void ListWidget::clearSelected() {
	if (_selected.empty()) {
		return;
	}
	if (hasSelectedText()) {
		repaintItem(_selected.begin()->first);
		_selected.clear();
	} else {
		_selected.clear();
		pushSelectedItems();
		update();
	}
}

void ListWidget::validateTrippleClickStartTime() {
	if (_trippleClickStartTime) {
		const auto elapsed = (crl::now() - _trippleClickStartTime);
		if (elapsed >= QApplication::doubleClickInterval()) {
			_trippleClickStartTime = 0;
		}
	}
}

void ListWidget::enterEventHook(QEnterEvent *e) {
	mouseActionUpdate(QCursor::pos());
	return RpWidget::enterEventHook(e);
}

void ListWidget::leaveEventHook(QEvent *e) {
	if (const auto item = _overLayout) {
		if (_overState.inside) {
			repaintItem(item);
			_overState.inside = false;
		}
	}
	ClickHandler::clearActive();
	Ui::Tooltip::Hide();
	if (!ClickHandler::getPressed() && _cursor != style::cur_default) {
		_cursor = style::cur_default;
		setCursor(_cursor);
	}
	return RpWidget::leaveEventHook(e);
}

QPoint ListWidget::clampMousePosition(QPoint position) const {
	return {
		std::clamp(position.x(), 0, std::max(0, width() - 1)),
		std::clamp(position.y(), _visibleTop, _visibleBottom - 1)
	};
}

void ListWidget::mouseActionUpdate(const QPoint &globalPosition) {
	if (_sections.empty()
		|| _visibleBottom <= _visibleTop
		|| _returnAnimation.animating()) {
		return;
	}

	_mousePosition = globalPosition;

	const auto local = mapFromGlobal(_mousePosition);
	const auto point = clampMousePosition(local);
	const auto [foundItem, section] = findItemByPointWithSection(point);
	const auto [layout, geometry, inside] = std::tie(
		foundItem.layout,
		foundItem.geometry,
		foundItem.exact);
	const auto state = MouseState{
		layout->getItem(),
		geometry.size(),
		point - geometry.topLeft(),
		inside
	};
	if (_overLayout != layout) {
		repaintItem(_overLayout);
		_overLayout = layout;
		repaintItem(geometry);
	}
	_overState = state;

	const auto inDragArea = canReorder()
		&& section
		&& section->isOneColumn()
		&& point.y() >= geometry.y()
		&& point.y() < geometry.bottom()
		&& ((point.x() - geometry.x())
			>= (geometry.width()
				- section->oneColumnRightPadding()
				- st::stickersReorderSkip));
	if (_inDragArea != inDragArea) {
		_inDragArea = inDragArea;
	}

	auto dragState = TextState();
	auto lnkhost = (ClickHandlerHost*)(nullptr);
	auto inTextSelection = _overState.inside
		&& (_overState.item == _pressState.item)
		&& hasSelectedText();
	if (_overLayout) {
		const auto cursorDeltaLength = [&] {
			const auto cursorDelta = (_overState.cursor - _pressState.cursor);
			return cursorDelta.manhattanLength();
		};
		const auto dragStartLength = [] {
			return QApplication::startDragDistance();
		};
		if (_overState.item != _pressState.item
			|| cursorDeltaLength() >= dragStartLength()) {
			if (_mouseAction == MouseAction::PrepareDrag) {
				_mouseAction = MouseAction::Dragging;
				InvokeQueued(this, [this] { performDrag(); });
			} else if (_mouseAction == MouseAction::PrepareSelect) {
				_mouseAction = MouseAction::Selecting;
			} else if (_mouseAction == MouseAction::PrepareReorder) {
				updateReorder(_mousePosition);
			}
		}
		if (_mouseAction == MouseAction::Reordering) {
			updateReorder(_mousePosition);
		}
		StateRequest request;
		if (_mouseAction == MouseAction::Selecting) {
			request.flags |= Ui::Text::StateRequest::Flag::LookupSymbol;
		} else {
			inTextSelection = false;
		}
		dragState = _overLayout->getState(_overState.cursor, request);
		lnkhost = _overLayout;
	}
	const auto lnkChanged = ClickHandler::setActive(dragState.link, lnkhost);
	if (lnkChanged || dragState.cursor != _mouseCursorState) {
		Ui::Tooltip::Hide();
	}
	if (dragState.link) {
		Ui::Tooltip::Show(1000, this);
	}

	if (_mouseAction == MouseAction::None) {
		_mouseCursorState = dragState.cursor;
		const auto cursor = computeMouseCursor();
		if (_cursor != cursor) {
			setCursor(_cursor = cursor);
		}
	} else if (_mouseAction == MouseAction::Selecting) {
		if (inTextSelection) {
			auto second = dragState.symbol;
			if (dragState.afterSymbol && _mouseSelectType == TextSelectType::Letters) {
				++second;
			}
			auto selState = TextSelection {
				std::min(second, _mouseTextSymbol),
				std::max(second, _mouseTextSymbol)
			};
			if (_mouseSelectType != TextSelectType::Letters) {
				selState = _overLayout->adjustSelection(selState, _mouseSelectType);
			}
			applyItemSelection(_overState.item, selState);
			const auto hasSelection = (selState == FullSelection)
				|| (selState.from != selState.to);
			if (!_wasSelectedText && hasSelection) {
				_wasSelectedText = true;
				setFocus();
			}
			clearDragSelection();
		} else if (_pressState.item) {
			updateDragSelection();
		}
	} else if (_mouseAction == MouseAction::Dragging) {
	}

	// #TODO scroll by drag
	//if (_mouseAction == MouseAction::Selecting) {
	//	_widget->checkSelectingScroll(mousePos);
	//} else {
	//	clearDragSelection();
	//	_widget->noSelectingScroll();
	//}
}

style::cursor ListWidget::computeMouseCursor() const {
	if (_inDragArea && canReorder()) {
		return style::cur_sizeall;
	} else if (ClickHandler::getPressed() || ClickHandler::getActive()) {
		return style::cur_pointer;
	} else if (selectionConsumesClick(_overState)) {
		return style::cur_pointer;
	} else if (!hasSelectedItems()
		&& (_mouseCursorState == CursorState::Text)) {
		return style::cur_text;
	}
	return style::cur_default;
}

void ListWidget::updateDragSelection() {
	auto fromState = _pressState;
	auto tillState = _overState;
	if (!fromState.item
		|| !tillState.item
		|| _provider->hasSelectRestriction()) {
		clearDragSelection();
		return;
	}
	const auto swapStates = isAfter(fromState, tillState);
	if (swapStates) {
		std::swap(fromState, tillState);
	}
	const auto already = hasSelectedItems() ? int(_selected.size()) : 0;
	const auto available = _selectedLimit - already;
	const auto single = (_sections.size() == 1);
	const auto limited = single
		&& int(_sections.front().items().size())
			> std::min(int(MaxSelectedItems), available);
	if ((_sectionsSortedById && _sections.size() > 1)
		|| (limited && (_sectionsSortedById || _controller->isDownloads()))) {
		selectFromAnchor(fromState, tillState, swapStates, available);
	} else {
		_provider->applyDragSelection(
			_dragSelected,
			fromState.item,
			SkipSelectFromItem(fromState),
			tillState.item,
			SkipSelectTillItem(tillState));
	}
	if (_dragSelected.empty()) {
		_dragSelectAction = DragSelectAction::None;
	} else if (_dragSelectAction == DragSelectAction::None) {
		const auto before = [&](const auto &a, const auto &b) {
			return swapStates
				? _provider->isAfter(a.first, b.first)
				: _provider->isAfter(b.first, a.first);
		};
		const auto first = _dragSelected.contains(_pressState.item)
			? _pressState.item
			: ranges::min_element(_dragSelected, before)->first.get();
		_dragSelectAction = isSelectedItem(_selected.find(first))
			? DragSelectAction::Deselecting
			: DragSelectAction::Selecting;
	}
	if (!_wasSelectedText
		&& !_dragSelected.empty()
		&& _dragSelectAction == DragSelectAction::Selecting) {
		_wasSelectedText = true;
		setFocus();
	}
	update();
}

void ListWidget::selectFromAnchor(
		const MouseState &from,
		const MouseState &till,
		bool reversed,
		int available) {
	_dragSelected.clear();
	const auto a = findSectionByItem(from.item);
	const auto b = findSectionByItem(till.item);
	if (a == end(_sections) || b == end(_sections) || a > b) {
		return;
	}
	const auto byItem = [](not_null<BaseLayout*> layout) {
		return layout->getItem().get();
	};
	const auto start = ranges::find(a->items(), from.item, byItem);
	const auto finish = ranges::find(b->items(), till.item, byItem);
	if (start == end(a->items()) || finish == end(b->items())) {
		return;
	}
	const auto first = int(start - begin(a->items()))
		+ SkipSelectFromItem(from);
	const auto last = int(finish - begin(b->items()))
		- SkipSelectTillItem(till);
	const auto step = reversed ? -1 : 1;
	const auto stop = reversed ? a : b;
	for (auto section = reversed ? b : a;; section += step) {
		const auto &items = section->items();
		const auto low = (section == a) ? first : 0;
		const auto high = (section == b) ? last : int(items.size()) - 1;
		auto i = reversed ? high : low;
		for (; i >= low && i <= high; i += step) {
			const auto item = items[i]->getItem();
			const auto selected = isSelectedItem(_selected.find(item));
			if (_dragSelectAction == DragSelectAction::None) {
				_dragSelectAction = selected
					? DragSelectAction::Deselecting
					: DragSelectAction::Selecting;
			}
			if (_dragSelectAction == DragSelectAction::Deselecting
				&& !selected) {
				continue;
			} else if (!selected && --available < 0) {
				return;
			}
			_dragSelected.emplace(
				item,
				_provider->computeSelectionData(item, FullSelection));
		}
		if (section == stop) {
			break;
		}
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
		Qt::MouseButton button) {
	mouseActionUpdate(globalPosition);
	if (button != Qt::LeftButton) {
		return;
	}

	ClickHandler::pressed();
	if (_pressState != _overState) {
		if (_pressState.item != _overState.item) {
			repaintItem(_pressState.item);
		}
		_pressState = _overState;
		repaintItem(_overLayout);
	}
	const auto pressLayout = _overLayout;

	_mouseAction = MouseAction::None;
	_pressWasInactive = Ui::WasInactivePress(
		_controller->parentController()->widget());
	if (_pressWasInactive) {
		Ui::MarkInactivePress(
			_controller->parentController()->widget(),
			false);
	}

	if (_inDragArea && canReorder() && !hasSelected()) {
		startReorder(globalPosition);
		if (_mouseAction == MouseAction::PrepareReorder) {
			return;
		}
	}

	if (_selectOnClick
		&& !_pressWasInactive
		&& selectionConsumesClick(_pressState)) {
		_mouseAction = MouseAction::PrepareSelect;
	} else if (ClickHandler::getPressed() && !hasSelected()) {
		_mouseAction = MouseAction::PrepareDrag;
		if (canReorder()) {
			startReorder(globalPosition);
		}
	} else if (hasSelectedItems()) {
		if (isItemUnderPressSelected() && ClickHandler::getPressed()) {
			// In shared media overview drag only by click handlers.
			_mouseAction = MouseAction::PrepareDrag; // start items drag
		} else if (!_pressWasInactive) {
			_mouseAction = MouseAction::PrepareSelect; // start items select
		}
	}
	if (_mouseAction == MouseAction::None && pressLayout) {
		validateTrippleClickStartTime();
		TextState dragState;
		const auto startDistance = (globalPosition
			- _trippleClickPoint).manhattanLength();
		const auto validStartPoint = startDistance
			< QApplication::startDragDistance();
		if (_trippleClickStartTime != 0 && validStartPoint) {
			StateRequest request;
			request.flags = Ui::Text::StateRequest::Flag::LookupSymbol;
			dragState = pressLayout->getState(_pressState.cursor, request);
			if (dragState.cursor == CursorState::Text) {
				const auto selStatus = TextSelection{
					dragState.symbol,
					dragState.symbol,
				};
				if (selStatus != FullSelection
					&& !hasSelectedItems()) {
					clearSelected();
					applyItemSelection(
						_pressState.item,
						selStatus);
					_mouseTextSymbol = dragState.symbol;
					_mouseAction = MouseAction::Selecting;
					_mouseSelectType = TextSelectType::Paragraphs;
					mouseActionUpdate(_mousePosition);
					_trippleClickStartTime = crl::now();
				}
			}
		} else {
			StateRequest request;
			request.flags = Ui::Text::StateRequest::Flag::LookupSymbol;
			dragState = pressLayout->getState(
				_pressState.cursor,
				request);
		}
		if (_mouseSelectType != TextSelectType::Paragraphs) {
			if (_pressState.inside) {
				_mouseTextSymbol = dragState.symbol;
				if (isPressInSelectedText(dragState)) {
					_mouseAction = MouseAction::PrepareDrag; // start text drag
				} else if (!_pressWasInactive) {
					if (requiredToStartDragging(pressLayout)) {
						_mouseAction = MouseAction::PrepareDrag;
					} else {
						if (dragState.afterSymbol) {
							++_mouseTextSymbol;
						}
						const auto selStatus = TextSelection{
							_mouseTextSymbol,
							_mouseTextSymbol,
						};
						if (selStatus != FullSelection
							&& !hasSelectedItems()) {
							clearSelected();
							applyItemSelection(
								_pressState.item,
								selStatus);
							_mouseAction = MouseAction::Selecting;
							repaintItem(pressLayout);
						} else if (
							!_provider->hasSelectRestriction()
							|| _selectOnClick) {
							_mouseAction = MouseAction::PrepareSelect;
						}
					}
				}
			} else if (!_pressWasInactive
				&& (!_provider->hasSelectRestriction()
					|| _selectOnClick)) {
				_mouseAction = MouseAction::PrepareSelect; // start items select
			}
		}
	}

	if (!pressLayout) {
		_mouseAction = MouseAction::None;
	} else if (_mouseAction == MouseAction::None) {
		mouseActionCancel();
	}
}

void ListWidget::mouseActionCancel() {
	_pressState = MouseState();
	_mouseAction = MouseAction::None;
	clearDragSelection();
	_wasSelectedText = false;
	cancelReorder();
//	_widget->noSelectingScroll(); // #TODO scroll by drag
}

void ListWidget::performDrag() {
	if (_mouseAction != MouseAction::Dragging) {
		return;
	} else if (_provider->hasSelectRestriction()) {
		return;
	}
	const auto pressedHandler = ClickHandler::getPressed();
	if (!pressedHandler
		|| dynamic_cast<VoiceSeekClickHandler*>(pressedHandler.get())) {
		return;
	}
	auto mimeData = std::unique_ptr<QMimeData>();
	auto pixmap = QPixmap();
	const auto document = reinterpret_cast<DocumentData*>(
		pressedHandler->property(
			kDocumentLinkMediaProperty).toULongLong());
	if (document) {
		const auto peer = (_controller->isDownloads() && _pressState.item)
			? _pressState.item->history()->peer.get()
			: _controller->key().peer();
		if ((peer && !peer->allowsForwarding())
			|| (_pressState.item && _pressState.item->forbidsForward())) {
			return;
		}
		const auto filepath = document->filepath(true);
		if (filepath.isEmpty()) {
			return;
		}
		mimeData = std::make_unique<QMimeData>();
		mimeData->setUrls({ QUrl::fromLocalFile(filepath) });
		if (const auto layout = _provider->lookupLayout(_pressState.item)) {
			if (const auto file = dynamic_cast<Overview::Layout::Document*>(
					layout)) {
				pixmap = Ui::PixmapFromImage(file->dragPreviewImage());
			}
		}
	} else {
		const auto text = pressedHandler->dragText();
		if (text.isEmpty()) {
			return;
		}
		mimeData = TextUtilities::MimeDataFromText(
			TextForMimeData::Simple(text));
		if (!mimeData) {
			return;
		}
	}

	// Running animations must keep ticking inside the drag's loop.
	Ui::Animations::Manager::SetScheduleWithInvokeQueued(true);
	const auto guard = gsl::finally([] {
		Ui::Animations::Manager::SetScheduleWithInvokeQueued(false);
	});
	// This call enters event loop and can destroy any QObject.
	_controller->parentController()->widget()->launchDrag(
		std::move(mimeData),
		crl::guard(this, [=] { mouseActionUpdate(QCursor::pos()); }),
		std::move(pixmap));
}

bool ListWidget::selectionConsumesClick(const MouseState &state) const {
	if (!_selectOnClick || !state.item || !state.inside) {
		return false;
	}
	const auto layout = _provider->lookupLayout(state.item);
	return layout ? layout->selectionConsumesClick(state.cursor) : true;
}

void ListWidget::mouseActionFinish(
		const QPoint &globalPosition,
		Qt::MouseButton button) {
	mouseActionUpdate(globalPosition);

	const auto pressState = base::take(_pressState);
	repaintItem(pressState.item);

	const auto selectionMode = hasSelectedItems() || _storiesAddToAlbumId;
	const auto clickStartsSelection = selectionConsumesClick(pressState);
	const auto simpleSelectionChange = pressState.item
		&& pressState.inside
		&& !_pressWasInactive
		&& (button != Qt::RightButton)
		&& (_mouseAction == MouseAction::PrepareDrag
			|| _mouseAction == MouseAction::PrepareSelect);
	if (_mouseAction == MouseAction::Reordering) {
		finishReorder();
		return;
	}
	if (_mouseAction == MouseAction::PrepareReorder) {
		_reorderState = {};
		_mouseAction = MouseAction::PrepareDrag;
	}
	const auto needSelectionToggle = simpleSelectionChange
		&& ((
			selectionMode
			&& (!_selectOnClick || clickStartsSelection))
			|| (_selectOnClick && clickStartsSelection));
	const auto needSelectionClear = simpleSelectionChange
		&& hasSelectedText();

	auto activated = ClickHandler::unpressed();
	if (_mouseAction == MouseAction::Dragging
		|| _mouseAction == MouseAction::Selecting) {
		activated = nullptr;
	} else if (needSelectionToggle || _storiesAddToAlbumId) {
		activated = nullptr;
	}

	_wasSelectedText = false;
	if (activated) {
		mouseActionCancel();
		const auto found = findItemByItem(pressState.item);
		const auto fullId = found
			? found->layout->getItem()->fullId()
			: FullMsgId();
		ActivateClickHandler(window(), activated, {
			button,
			QVariant::fromValue(ClickHandlerContext{
				.itemId = fullId,
				.sessionWindow = base::make_weak(
					_controller->parentController()),
			})
		});
		return;
	}

	if (needSelectionToggle) {
		toggleItemSelection(pressState.item);
	} else if (needSelectionClear) {
		clearSelected();
	} else if (_mouseAction == MouseAction::Selecting) {
		if (!_dragSelected.empty()) {
			applyDragSelection();
		} else if (!_selected.empty() && !_pressWasInactive) {
			const auto selection = _selected.cbegin()->second;
			if (selection.text != FullSelection
				&& selection.text.from == selection.text.to) {
				clearSelected();
				//_controller->parentController()->window()->setInnerFocus(); // #TODO focus
			}
		}
	}
	_mouseAction = MouseAction::None;
	_mouseSelectType = TextSelectType::Letters;
	//_widget->noSelectingScroll(); // #TODO scroll by drag
	//_widget->updateTopBarSelection();

	//if (QGuiApplication::clipboard()->supportsSelection() && hasSelectedText()) { // #TODO linux clipboard
	//	TextUtilities::SetClipboardText(_selected.cbegin()->first->selectedText(_selected.cbegin()->second), QClipboard::Selection);
	//}
}

void ListWidget::applyDragSelection() {
	if (!_provider->hasSelectRestriction()) {
		applyDragSelection(_selected);
	}
	clearDragSelection();
	pushSelectedItems();
}

void ListWidget::applyDragSelection(SelectedMap &applyTo) const {
	if (_dragSelectAction == DragSelectAction::Selecting) {
		for (auto &[item, data] : _dragSelected) {
			ChangeItemSelection(
				applyTo,
				item,
				_provider->computeSelectionData(item, FullSelection),
				_selectedLimit);
		}
	} else if (_dragSelectAction == DragSelectAction::Deselecting) {
		for (auto &[item, data] : _dragSelected) {
			applyTo.remove(item);
		}
	}
}

void ListWidget::refreshHeight() {
	resize(width(), recountHeight());
	update();
}

int ListWidget::recountHeight() {
	if (_sections.empty()) {
		if (const auto count = _provider->fullCount()) {
			if (*count == 0) {
				return 0;
			}
		}
	}
	const auto cachedPadding = padding();
	auto result = cachedPadding.top();
	for (auto &section : _sections) {
		section.setTop(result);
		result += section.height();
	}
	return result + cachedPadding.bottom();
}

void ListWidget::mouseActionUpdate() {
	mouseActionUpdate(_mousePosition);
}

std::vector<ListSection>::iterator ListWidget::findSectionByItem(
		not_null<const HistoryItem*> item) {
	if (_sections.size() < 2) {
		return _sections.begin();
	}
	Assert(_sectionsSortedById);
	return ranges::lower_bound(
		_sections,
		GetUniversalId(item),
		std::greater<>(),
		[](const Section &section) { return section.minId(); });
}

auto ListWidget::findSectionAfterTop(
		int top) -> std::vector<Section>::iterator {
	return ranges::lower_bound(
		_sections,
		top,
		std::less_equal<>(),
		[](const Section &section) { return section.bottom(); });
}

auto ListWidget::findSectionAfterTop(
		int top) const -> std::vector<Section>::const_iterator {
	return ranges::lower_bound(
		_sections,
		top,
		std::less_equal<>(),
		[](const Section &section) { return section.bottom(); });
}

auto ListWidget::findSectionAfterBottom(
		std::vector<Section>::const_iterator from,
		int bottom) const -> std::vector<Section>::const_iterator {
	return ranges::lower_bound(
		from,
		_sections.end(),
		bottom,
		std::less<>(),
		[](const Section &section) { return section.top(); });
}

void ListWidget::startReorder(const QPoint &globalPos) {
	if (!canReorder() || _mouseAction == MouseAction::Selecting) {
		return;
	}
	const auto mapped = mapFromGlobal(globalPos);
	const auto foundWithSection = findItemByPointWithSection(mapped);
	if (!foundWithSection.section) {
		return;
	}
	if (foundWithSection.section->isOneColumn()
		? !_inDragArea
		: !foundWithSection.item.exact) {
		return;
	}
	const auto index = itemIndexFromPoint(mapped
		- QPoint(foundWithSection.section->oneColumnRightPadding(), 0));
	if (index < 0) {
		return;
	}

	if (_reorderDescriptor.filter) {
		const auto item = foundWithSection.item.layout->getItem();
		if (!_reorderDescriptor.filter(item)) {
			return;
		}
	}
	_reorderState.enabled = true;
	_reorderState.index = index;
	_reorderState.targetIndex = index;
	_reorderState.startPos = globalPos;
	_reorderState.dragPoint = mapped
		- foundWithSection.item.geometry.topLeft();
	_reorderState.item = foundWithSection.item.layout;
	_reorderState.section = foundWithSection.section;
	_mouseAction = MouseAction::PrepareReorder;
}

void ListWidget::updateReorder(const QPoint &globalPos) {
	if (!_reorderState.enabled || _returnAnimation.animating()) {
		return;
	}
	const auto distance
		= (globalPos - _reorderState.startPos).manhattanLength();
	if (_mouseAction == MouseAction::PrepareReorder
		&& distance > QApplication::startDragDistance()) {
		_mouseAction = MouseAction::Reordering;
	}
	if (_mouseAction == MouseAction::Reordering) {
		const auto mapped = mapFromGlobal(globalPos);
		auto localPos = mapped - _reorderState.dragPoint;

		auto currentIndex = 0;
		for (const auto &section : _sections) {
			const auto sectionSize = int(section.items().size());
			if (_reorderState.index >= currentIndex
				&& _reorderState.index < currentIndex + sectionSize) {
				if (section.isOneColumn()) {
					localPos.setX(_reorderState.item
						? itemGeometryByIndex(_reorderState.index).x()
						: localPos.x());
				}
				break;
			}
			currentIndex += sectionSize;
		}

		_reorderState.currentPos = localPos;
		const auto newIndex = itemIndexFromPoint(mapped);
		if (newIndex >= 0 && newIndex != _reorderState.targetIndex) {
			_reorderState.targetIndex = newIndex;
			updateShiftAnimations();
		}
		update();
	}
}

void ListWidget::finishReorder() {
	if (_returnAnimation.animating()) {
		return;
	}
	if (!_reorderState.enabled || _mouseAction != MouseAction::Reordering) {
		cancelReorder();
		return;
	}
	finishShiftAnimations();
	if (_reorderState.index != _reorderState.targetIndex) {
		reorderItemsInSections(
			_reorderState.index,
			_reorderState.targetIndex);
		if (_reorderDescriptor.save) {
			const auto skipped = _provider->skippedAtTop();
			_reorderDescriptor.save(
				skipped + _reorderState.index,
				skipped + _reorderState.targetIndex,
				[=] { /* done */ },
				[=] { /* fail */ }
			);
		}
	}

	const auto targetIndex = _reorderState.targetIndex;
	const auto draggedItem = _reorderState.item;
	if (draggedItem) {
		const auto targetGeometry = itemGeometryByIndex(targetIndex);
		if (!targetGeometry.isEmpty()) {
			const auto startPos = _reorderState.currentPos;
			const auto endPos = targetGeometry.topLeft()
				+ rect::m::pos::tl(padding());
			const auto callback = [=](float64 progress) {
				const auto currentPos = QPoint(
					startPos.x() + (endPos.x() - startPos.x()) * progress,
					startPos.y() + (endPos.y() - startPos.y()) * progress);
				_reorderState.currentPos = currentPos;
				update();
				if (progress == 1.) {
					cancelReorder();
				}
			};
			_returnAnimation.start(
				std::move(callback),
				0.,
				1.,
				st::slideWrapDuration);
			return;
		}
	}
	cancelReorder();
}

void ListWidget::cancelReorder() {
	_reorderState = {};
	finishShiftAnimations();
	_mouseAction = MouseAction::None;
	update();
}

void ListWidget::dropReorderState() {
	// Unlike cancelReorder(), this must not use finishShiftAnimations(),
	// which starts callbacks capturing layout pointers that may be about
	// to be destroyed.
	_reorderState = {};
	_returnAnimation.stop();
	if (_mouseAction == MouseAction::PrepareReorder
		|| _mouseAction == MouseAction::Reordering) {
		_mouseAction = MouseAction::None;
	}
}

void ListWidget::updateShiftAnimations() {
	if (_reorderState.index < 0 || _reorderState.targetIndex < 0) {
		return;
	}
	const auto fromIndex = _reorderState.index;
	const auto toIndex = _reorderState.targetIndex;
	auto itemIndex = 0;
	for (const auto &section : _sections) {
		for (const auto &item : section.items()) {
			if (itemIndex == fromIndex) {
				++itemIndex;
				continue;
			}
			auto targetShift = 0;
			if (fromIndex < toIndex
				&& itemIndex > fromIndex
				&& itemIndex <= toIndex) {
				targetShift = -1;
			} else if (fromIndex > toIndex
				&& itemIndex >= toIndex
				&& itemIndex < fromIndex) {
				targetShift = 1;
			}
			auto &animation = _shiftAnimations[itemIndex];
			if (animation.targetShift != targetShift) {
				animation.targetShift = targetShift;
				const auto fromGeometry = itemGeometryByIndex(itemIndex);
				const auto toGeometry = itemGeometryByIndex(itemIndex
					+ targetShift);
				if (!fromGeometry.isEmpty() && !toGeometry.isEmpty()) {
					const auto deltaX = toGeometry.x() - fromGeometry.x();
					const auto deltaY = toGeometry.y() - fromGeometry.y();
					animation.xAnimation.start(
						[=](float64 progress) {
							item->setShiftX(progress);
							update();
						},
						0,
						deltaX,
						st::slideWrapDuration);
					animation.yAnimation.start(
						[=](float64 progress) {
							item->setShiftY(progress);
							update();
						},
						0,
						deltaY,
						st::slideWrapDuration);
				}
				animation.shift = targetShift;
			}
			++itemIndex;
		}
	}
}

int ListWidget::itemIndexFromPoint(QPoint point) const {
	if (_sections.empty()) {
		return -1;
	}
	const auto found = findItemByPoint(point);
	if (!found.exact) {
		return -1;
	}
	auto index = 0;
	for (const auto &section : _sections) {
		for (const auto &item : section.items()) {
			if (item == found.layout) {
				return index;
			}
			++index;
		}
	}
	return -1;
}

QRect ListWidget::itemGeometryByIndex(int index) {
	if (index < 0) {
		return QRect();
	}
	auto currentIndex = 0;
	for (const auto &section : _sections) {
		for (const auto &item : section.items()) {
			if (currentIndex == index) {
				return section.findItemDetails(item).geometry;
			}
			++currentIndex;
		}
	}
	return QRect();
}

BaseLayout* ListWidget::itemByIndex(int index) {
	if (index < 0) {
		return nullptr;
	}
	auto currentIndex = 0;
	for (const auto &section : _sections) {
		for (const auto &item : section.items()) {
			if (currentIndex == index) {
				return item;
			}
			++currentIndex;
		}
	}
	return nullptr;
}

bool ListWidget::canReorder() const {
	return !!_reorderDescriptor.save;
}

void ListWidget::reorderItemsInSections(int oldIndex, int newIndex) {
	if (oldIndex == newIndex || _sections.empty()) {
		return;
	}

	auto currentIndex = 0;
	auto oldSection = (Section*)(nullptr);
	auto newSection = (Section*)(nullptr);
	auto oldSectionIndex = -1;
	auto newSectionIndex = -1;

	for (auto &section : _sections) {
		const auto sectionSize = int(section.items().size());
		if (oldIndex >= currentIndex
			&& oldIndex < currentIndex + sectionSize) {
			oldSection = &section;
			oldSectionIndex = oldIndex - currentIndex;
		}
		if (newIndex >= currentIndex
			&& newIndex < currentIndex + sectionSize) {
			newSection = &section;
			newSectionIndex = newIndex - currentIndex;
		}
		currentIndex += sectionSize;
	}

	if (!oldSection || !newSection) {
		return;
	}

	if (oldSection == newSection) {
		oldSection->reorderItems(oldSectionIndex, newSectionIndex);
		refreshHeight();
	}
}

void ListWidget::resetAllItemShifts() {
	for (auto &section : _sections) {
		for (const auto &item : section.items()) {
			item->setShiftX(0);
			item->setShiftY(0);
		}
	}
}

void ListWidget::finishShiftAnimations() {
	for (auto &[index, animation] : _shiftAnimations) {
		const auto item = itemByIndex(index);
		if (!item) {
			continue;
		}
		const auto animating = animation.xAnimation.animating()
			|| animation.yAnimation.animating();
		const auto geometry = itemGeometryByIndex(index);
		animation.xAnimation.stop();
		animation.yAnimation.stop();
		if (animating) {
			++_activeShiftAnimations;
			animation.xAnimation.start(
				[=](float64 progress) {
					if (item) item->setShiftX(progress);
					update();
					if (progress == 1.) {
						--_activeShiftAnimations;
						if (_activeShiftAnimations == 0) {
							_shiftAnimations.clear();
						}
					}
				},
				animation.xAnimation.value(0),
				0,
				st::slideWrapDuration);
			++_activeShiftAnimations;
			animation.yAnimation.start(
				[=](float64 progress) {
					if (item) item->setShiftY(progress);
					update();
					if (progress == 1.) {
						--_activeShiftAnimations;
						if (_activeShiftAnimations == 0) {
							_shiftAnimations.clear();
						}
					}
				},
				(animation.targetShift < 0)
					? (item->shift().y() + geometry.height())
					: (item->shift().y() - geometry.height()),
				0,
				st::slideWrapDuration);
		}
	}
	if (_activeShiftAnimations == 0) {
		_shiftAnimations.clear();
	}
	resetAllItemShifts();
}

ListWidget::~ListWidget() {
	if (_contextMenu) {
		// We don't want it to be called after ListWidget is destroyed.
		_contextMenu->setDestroyedCallback(nullptr);
	}
}

void ListWidget::jumpToMessage(MsgId msgId) {
	_provider->jumpToMessage(msgId, [=](FullMsgId fullId) {
		if (const auto i = session().data().message(fullId)) {
			_scrollTopState.position = _provider->scrollTopStatePosition(i);
			_scrollTopState.item = i;
		}
	});
}

void ListWidget::setTopOverlayHeight(int height) {
	if (_topOverlayHeight != height) {
		_topOverlayHeight = height;
		update(_dateBadge->rect);
	}
}

void ListWidget::setExternalViewportHeight(int height) {
	height = std::max(height, 0);
	if (_externalViewportHeight == height) {
		return;
	}
	_externalViewportHeight = height;
	checkMoveToOtherViewer();
}

} // namespace Media
} // namespace Info
