/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/invoke_queued.h"
#include "info/global_media/info_global_media_provider.h"
#include "info/media/info_media_common.h"
#include "info/media/info_media_widget.h"
#include "overview/overview_layout_delegate.h"
#include "ui/widgets/tooltip.h"
#include "ui/rows_scroll_cache.h"
#include "ui/rp_widget.h"

#include <optional>

class DeleteMessagesBox;

namespace Main {
class Session;
} // namespace Main

namespace HistoryView {
struct TextState;
struct StateRequest;
enum class CursorState : char;
enum class PointState : char;
} // namespace HistoryView

namespace Ui {
class PopupMenu;
class BoxContent;
} // namespace Ui

namespace Overview {
namespace Layout {
class ItemBase;
} // namespace Layout
} // namespace Overview

namespace Window {
class SessionController;
} // namespace Window

namespace Info {

class AbstractController;

namespace Media {

struct ListFoundItem;
struct ListFoundItemWithSection;
struct ListContext;
class ListSection;
class ListProvider;
class ListZoom;

struct GlobalMediaSliceRow {
	Data::MessagePosition position;
	QRect geometry;
};

struct GlobalMediaSliceView {
	GlobalMedia::GlobalMediaSliceSnapshot slice;
	std::vector<GlobalMediaSliceRow> rows;
};

class ListWidget final
	: public Ui::RpWidget
	, public Overview::Layout::Delegate
	, public Ui::AbstractTooltipShower {
public:
	ListWidget(
		QWidget *parent,
		not_null<AbstractController*> controller,
		std::unique_ptr<ListProvider> provider = nullptr);
	~ListWidget();

	Main::Session &session() const;

	void restart();

	rpl::producer<int> scrollToRequests() const;
	[[nodiscard]] std::optional<int> fullCount() const;
	[[nodiscard]] rpl::producer<std::optional<int>> fullCountValue() const;
	[[nodiscard]] auto globalMediaSliceViewValue() const
		-> rpl::producer<std::optional<GlobalMediaSliceView>>;
	[[nodiscard]] rpl::producer<> globalMediaSliceRefreshStarts() const;
	[[nodiscard]] bool globalMediaSliceRefreshInProgress() const;
	void setGlobalMediaEmbeddedViewport();
	rpl::producer<SelectedItems> selectedListValue() const;
	void setPreloadEnabled(bool enabled);
	[[nodiscard]] int heightForFirstRows(int count) const;
	[[nodiscard]] bool allRowsDisplayed() const;
	[[nodiscard]] bool hasRows() const;
	void selectionAction(SelectionAction action);
	void setSelectOnClick(bool enabled);
	void selectItem(not_null<HistoryItem*> item);
	void selectAll();
	using ContextMenuFactory = Fn<void(
		not_null<Ui::PopupMenu*>,
		not_null<HistoryItem*>)>;
	void setContextMenuFactory(ContextMenuFactory factory);
	void setSelectedLimit(int limit);

	struct ReorderDescriptor {
		Fn<void(int old, int pos, Fn<void()> done, Fn<void()> fail)> save;
		Fn<bool(HistoryItem*)> filter;
	};

	void setReorderDescriptor(ReorderDescriptor descriptor);

	QRect getCurrentSongGeometry();
	rpl::producer<> checkForHide() const {
		return _checkForHide.events();
	}
	bool preventAutoHide() const;

	void saveState(not_null<Memento*> memento);
	void restoreState(not_null<Memento*> memento);

	void jumpToMessage(MsgId msgId);

	void setTopOverlayHeight(int height);

	void setExternalViewportHeight(int height);

	bool processZoomWheel(not_null<QWheelEvent*> e);
	void zoomIn();
	void zoomOut();
	[[nodiscard]] bool canZoomIn() const;
	[[nodiscard]] bool canZoomOut() const;

	// Overview::Layout::Delegate
	void registerHeavyItem(not_null<const BaseLayout*> item) override;
	void unregisterHeavyItem(not_null<const BaseLayout*> item) override;
	void repaintItem(not_null<const BaseLayout*> item) override;
	bool itemVisible(not_null<const BaseLayout*> item) override;
	bool keepPhotoMediaLoaded() override;
	not_null<StickerPremiumMark*> hiddenMark() override;

	// AbstractTooltipShower interface
	QString tooltipText() const override;
	QPoint tooltipPos() const override;
	bool tooltipWindowActive() const override;

	void openPhoto(not_null<PhotoData*> photo, FullMsgId id) override;
	void openDocument(
		not_null<DocumentData*> document,
		FullMsgId id,
		bool showInMediaView = false) override;

private:
	friend class ListZoom;

	struct DateBadge;
	using Section = ListSection;
	using FoundItem = ListFoundItem;
	using CursorState = HistoryView::CursorState;
	using TextState = HistoryView::TextState;
	using StateRequest = HistoryView::StateRequest;
	using SelectionData = ListItemSelectionData;
	using SelectedMap = ListSelectedMap;
	using DragSelectAction = ListDragSelectAction;
	enum class MouseAction {
		None,
		PrepareDrag,
		Dragging,
		PrepareSelect,
		Selecting,
		PrepareReorder,
		Reordering,
	};
	struct ReorderState {
		bool enabled = false;
		int index = -1;
		int targetIndex = -1;
		QPoint startPos;
		QPoint dragPoint;
		QPoint currentPos;
		BaseLayout *item = nullptr;
		const Section *section = nullptr;
	};
	struct ShiftAnimation {
		Ui::Animations::Simple xAnimation;
		Ui::Animations::Simple yAnimation;
		int shift = 0;
		int targetShift = 0;
	};
	struct MouseState {
		HistoryItem *item = nullptr;
		QSize size;
		QPoint cursor;
		bool inside = false;

		inline bool operator==(const MouseState &other) const {
			return (item == other.item)
				&& (cursor == other.cursor);
		}
		inline bool operator!=(const MouseState &other) const {
			return !(*this == other);
		}

	};
	enum class ContextMenuSource {
		Mouse,
		Touch,
		Other,
	};

	int resizeGetHeight(int newWidth) override;
	void visibleTopBottomUpdated(
		int visibleTop,
		int visibleBottom) override;

	bool eventHook(QEvent *e) override;
	void paintEvent(QPaintEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *e) override;
	void mouseDoubleClickEvent(QMouseEvent *e) override;
	void contextMenuEvent(QContextMenuEvent *e) override;
	void enterEventHook(QEnterEvent *e) override;
	void leaveEventHook(QEvent *e) override;

	void start();
	int recountHeight();
	void refreshHeight();
	void refreshHeightAfterRemoval();
	void removeLayoutFromSections(not_null<BaseLayout*> layout);
	bool removeItemFromSection(
		not_null<const HistoryItem*> item,
		std::vector<ListSection>::iterator i);
	void subscribeToSession(
		not_null<Main::Session*> session,
		rpl::lifetime &lifetime);

	void setupSelectRestriction();
	[[nodiscard]] bool showDrawButton() const;

	[[nodiscard]] MsgId topicRootId() const;
	[[nodiscard]] PeerId monoforumPeerId() const;

	QMargins padding() const;
	bool isItemLayout(
		not_null<const HistoryItem*> item,
		BaseLayout *layout) const;
	void repaintItem(const HistoryItem *item);
	void repaintItem(const BaseLayout *item);
	void repaintItem(QRect itemGeometry);
	void itemRemoved(not_null<const HistoryItem*> item);
	void itemLayoutChanged(not_null<const HistoryItem*> item);

	void refreshRows();
	[[nodiscard]] GlobalMedia::Provider *globalMediaProvider() const;
	[[nodiscard]] auto computeGlobalMediaSliceView() const
		-> std::optional<GlobalMediaSliceView>;
	void invalidateGlobalMediaSliceView();
	void markStoryMsgsSelected();
	void trackSession(not_null<Main::Session*> session);
	void sessionEnded();

	[[nodiscard]] SelectedItems collectSelectedItems() const;
	[[nodiscard]] MessageIdsList collectSelectedIds() const;
	[[nodiscard]] MessageIdsList collectSelectedIds(
		const SelectedItems &items) const;
	void pushSelectedItems();
	[[nodiscard]] bool hasSelected() const;
	[[nodiscard]] bool isSelectedItem(
		const SelectedMap::const_iterator &i) const;
	void removeItemSelection(
		const SelectedMap::const_iterator &i);
	[[nodiscard]] bool hasSelectedText() const;
	[[nodiscard]] bool hasSelectedItems() const;
	[[nodiscard]] bool hasCopyRestrictionForSelected() const;
	void clearSelected();
	void forwardSelected();
	void forwardItem(GlobalMsgId globalId);
	void forwardItems(MessageIdsList &&items);
	void deleteSelected();
	void toggleStoryPinSelected();
	void toggleStoryInProfileSelected(bool toProfile);
	void deleteItem(GlobalMsgId globalId);
	void deleteItems(SelectedItems &&items, Fn<void()> confirmed = nullptr);
	void toggleStoryInProfile(
		MessageIdsList &&items,
		bool toProfile,
		Fn<void()> confirmed = nullptr);
	void toggleStoryPin(
		MessageIdsList &&items,
		bool pin,
		Fn<void()> confirmed = nullptr);
	void applyItemSelection(
		HistoryItem *item,
		TextSelection selection);
	void toggleItemSelection(not_null<HistoryItem*> item);
	[[nodiscard]] SelectedMap::iterator itemUnderPressSelection();
	[[nodiscard]] auto itemUnderPressSelection() const
		-> SelectedMap::const_iterator;
	bool isItemUnderPressSelected() const;
	[[nodiscard]] bool requiredToStartDragging(
		not_null<BaseLayout*> layout) const;
	[[nodiscard]] bool isPressInSelectedText(TextState state) const;
	void applyDragSelection();
	void applyDragSelection(SelectedMap &applyTo) const;

	[[nodiscard]] bool isAfter(
		const MouseState &a,
		const MouseState &b) const;
	[[nodiscard]] static bool SkipSelectFromItem(const MouseState &state);
	[[nodiscard]] static bool SkipSelectTillItem(const MouseState &state);

	[[nodiscard]] std::vector<Section>::iterator findSectionByItem(
		not_null<const HistoryItem*> item);
	[[nodiscard]] std::vector<Section>::iterator findSectionAfterTop(
		int top);
	[[nodiscard]] std::vector<Section>::const_iterator findSectionAfterTop(
		int top) const;
	[[nodiscard]] auto findSectionAfterBottom(
		std::vector<Section>::const_iterator from,
		int bottom) const -> std::vector<Section>::const_iterator;
	[[nodiscard]] auto findSectionAndItem(QPoint point) const
		-> std::pair<std::vector<Section>::const_iterator, FoundItem>;
	[[nodiscard]] FoundItem findItemByPoint(QPoint point) const;
	[[nodiscard]] ListFoundItemWithSection findItemByPointWithSection(QPoint point) const;
	[[nodiscard]] std::optional<FoundItem> findItemByItem(
		const HistoryItem *item);
	[[nodiscard]] FoundItem findItemDetails(not_null<BaseLayout*> item);
	[[nodiscard]] FoundItem foundItemInSection(
		const FoundItem &item,
		const Section &section) const;

	[[nodiscard]] ListScrollTopState countScrollState() const;
	[[nodiscard]] ListScrollTopState countScrollState(QPoint anchor) const;
	void saveScrollState();
	void restoreScrollState();

	[[nodiscard]] QPoint clampMousePosition(QPoint position) const;
	void mouseActionStart(
		const QPoint &globalPosition,
		Qt::MouseButton button);
	void mouseActionUpdate(const QPoint &globalPosition);
	void mouseActionUpdate();
	void mouseActionFinish(
		const QPoint &globalPosition,
		Qt::MouseButton button);
	void mouseActionCancel();
	void performDrag();
	[[nodiscard]] bool selectionConsumesClick(
		const MouseState &state) const;
	[[nodiscard]] style::cursor computeMouseCursor() const;
	void showContextMenu(
		QContextMenuEvent *e,
		ContextMenuSource source);

	void updateDragSelection();
	void selectFromAnchor(
		const MouseState &from,
		const MouseState &till,
		bool reversed,
		int available);
	void clearDragSelection();

	void updateDateBadgeFor(int top);
	void scrollDateCheck();
	void scrollDateHide();
	void toggleScrollDateShown();

	void trySwitchToWordSelection();
	void switchToWordSelection();
	void validateTrippleClickStartTime();
	void checkMoveToOtherViewer();
	void clearHeavyItems();

	void setActionBoxWeak(base::weak_qptr<Ui::BoxContent> box);

	void setupStoriesTrackIds();

	void startReorder(const QPoint &globalPos);
	void updateReorder(const QPoint &globalPos);
	void finishReorder();
	void cancelReorder();
	void dropReorderState();
	void updateShiftAnimations();
	[[nodiscard]] int itemIndexFromPoint(QPoint point) const;
	[[nodiscard]] QRect itemGeometryByIndex(int index);
	[[nodiscard]] BaseLayout *itemByIndex(int index);
	[[nodiscard]] bool canReorder() const;
	void reorderItemsInSections(int oldIndex, int newIndex);
	void resetAllItemShifts();
	void finishShiftAnimations();

	const not_null<AbstractController*> _controller;
	const std::unique_ptr<ListProvider> _provider;

	// Cached: we can outlive the controller, and this never changes.
	const bool _sectionsSortedById = false;

	SingleQueuedInvokation _checkMoveToOtherViewer;

	base::flat_set<not_null<const BaseLayout*>> _heavyLayouts;
	bool _heavyLayoutsInvalidated = false;
	std::vector<Section> _sections;
	Ui::RowsScrollCache _rowsScrollCache;

	int _visibleTop = 0;
	int _visibleBottom = 0;
	bool _preloadEnabled = true;
	ListScrollTopState _scrollTopState;
	rpl::event_stream<int> _scrollToRequests;
	rpl::event_stream<std::optional<int>> _fullCountUpdates;
	std::optional<GlobalMediaSliceView> _globalMediaSliceView;
	rpl::event_stream<std::optional<GlobalMediaSliceView>>
		_globalMediaSliceViewChanges;
	rpl::event_stream<> _globalMediaSliceRefreshStarts;
	bool _globalMediaSliceRefreshInProgress = false;
	bool _globalMediaEmbeddedViewport = false;

	std::unique_ptr<ListZoom> _zoom;

	MouseAction _mouseAction = MouseAction::None;
	TextSelectType _mouseSelectType = TextSelectType::Letters;
	QPoint _mousePosition;
	MouseState _overState;
	MouseState _pressState;
	BaseLayout *_overLayout = nullptr;
	HistoryItem *_contextItem = nullptr;
	CursorState _mouseCursorState = CursorState();
	uint16 _mouseTextSymbol = 0;
	bool _pressWasInactive = false;
	SelectedMap _selected;
	SelectedMap _dragSelected;
	rpl::event_stream<SelectedItems> _selectedListStream;
	style::cursor _cursor = style::cur_default;
	DragSelectAction _dragSelectAction = DragSelectAction::None;
	bool _wasSelectedText = false; // was some text selected in current drag action
	bool _selectOnClick = false;

	const std::unique_ptr<DateBadge> _dateBadge;
	int _topOverlayHeight = 0;
	int _externalViewportHeight = 0;

	int _selectedLimit = 0;
	int _storiesAddToAlbumId = 0;
	int _storiesAddToAlbumTotal = 0;
	base::flat_set<StoryId> _storiesInAlbum;
	base::flat_set<MsgId> _storyMsgsToMarkSelected;
	std::unique_ptr<StickerPremiumMark> _hiddenMark;

	base::unique_qptr<Ui::PopupMenu> _contextMenu;
	rpl::event_stream<> _checkForHide;
	base::weak_qptr<Ui::BoxContent> _actionBoxWeak;
	rpl::lifetime _actionBoxWeakLifetime;

	QPoint _trippleClickPoint;
	crl::time _trippleClickStartTime = 0;

	base::flat_map<not_null<Main::Session*>, rpl::lifetime> _trackedSessions;

	ReorderState _reorderState;
	base::flat_map<int, ShiftAnimation> _shiftAnimations;
	int _activeShiftAnimations = 0;
	Ui::Animations::Simple _returnAnimation;
	ReorderDescriptor _reorderDescriptor;
	ContextMenuFactory _contextMenuFactory;
	bool _inDragArea = false;

};

} // namespace Media
} // namespace Info
