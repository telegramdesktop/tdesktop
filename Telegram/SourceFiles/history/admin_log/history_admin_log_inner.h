/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/timer.h"
#include "history/admin_log/history_admin_log_filter_value.h"
#include "history/admin_log/history_admin_log_item.h"
#include "history/view/history_view_cursor_state.h"
#include "history/view/history_view_element.h"
#include "history/history_view_highlight_manager.h"
#include "menu/menu_antispam_validator.h"
#include "mtproto/sender.h"
#include "tgw/tgw_scroll.h"
#include "ui/controls/swipe_handler.h"
#include "ui/effects/animations.h"
#include "ui/widgets/scroll_area.h"
#include "ui/widgets/tooltip.h"
#include "ui/rp_widget.h"

class QPainter;

struct ChatRestrictionsInfo;

namespace Main {
class Session;
} // namespace Main

namespace HistoryView {
class Element;
struct TextState;
struct StateRequest;
enum class CursorState : char;
enum class PointState : char;
} // namespace HistoryView

namespace HistoryView::ReplyButton {
class Manager;
} // namespace HistoryView::ReplyButton

namespace Ui {
class PopupMenu;
class ChatStyle;
class ChatTheme;
struct PeerUserpicView;
struct ChatPaintContext;
} // namespace Ui

namespace Tgw {
class ListSelection;
class WidgetSelection;
class WidgetTouch;
} // namespace Tgw

namespace Window {
class SessionController;
} // namespace Window

namespace AdminLog {

class SectionMemento;

struct DeleteGroup {
	uint64 eventId = 0;
	UserId adminId;
	int startIndex = -1;
	int endIndex = -1;
	int eventCount = 0;
};

class InnerWidget final
	: public Ui::RpWidget
	, public Ui::AbstractTooltipShower
	, public HistoryView::ElementDelegate {
public:
	InnerWidget(
		QWidget *parent,
		not_null<Window::SessionController*> controller,
		not_null<ChannelData*> channel);

	[[nodiscard]] Main::Session &session() const;
	[[nodiscard]] not_null<Ui::ChatTheme*> theme() const {
		return _theme.get();
	}

	[[nodiscard]] rpl::producer<> showSearchSignal() const;
	[[nodiscard]] rpl::producer<int> scrollToSignal() const;
	[[nodiscard]] rpl::producer<> cancelSignal() const;
	[[nodiscard]] rpl::producer<int> newEventsCountValue() const;
	[[nodiscard]] Ui::Controls::SwipeHandoff touchSwipeHandoff();
	void resetNewEventsCount();
	[[nodiscard]] bool canCopySelected() const;

	[[nodiscard]] not_null<ChannelData*> channel() const {
		return _channel;
	}

	Ui::ChatPaintContext preparePaintContext(QRect clip) const;

	// Set the correct scroll position after being resized.
	void restoreScrollPosition();

	void resizeToWidth(int newWidth, int minHeight);

	void saveState(not_null<SectionMemento*> memento);
	void restoreState(not_null<SectionMemento*> memento);

	// Whether the top / bottom edge has no more events to page in.
	[[nodiscard]] bool loadedAtTop() const {
		return _upLoaded;
	}
	[[nodiscard]] bool loadedAtBottom() const {
		return _downLoaded;
	}

	// Empty "flags" means all events.
	void applyFilter(FilterValue &&value);
	void applySearch(const QString &query);
	void showFilter(Fn<void(FilterValue &&filter)> callback);

	// Ui::AbstractTooltipShower interface.
	QString tooltipText() const override;
	QPoint tooltipPos() const override;
	bool tooltipWindowActive() const override;

	// HistoryView::ElementDelegate interface.
	HistoryView::Context elementContext() override;
	bool elementUnderCursor(
		not_null<const HistoryView::Element*> view) override;
	HistoryView::SelectionModeResult elementInSelectionMode(
		const HistoryView::Element *view) override;
	bool elementIntersectsRange(
		not_null<const HistoryView::Element*> view,
		int from,
		int till) override;
	void elementStartStickerLoop(
		not_null<const HistoryView::Element*> view) override;
	void elementShowPollResults(
		not_null<PollData*> poll,
		FullMsgId context) override;
	void elementShowAddPollOption(
		not_null<HistoryView::Element*> view,
		not_null<PollData*> poll,
		FullMsgId context,
		QRect optionRect) override;
	void elementSubmitAddPollOption(FullMsgId context) override;
	void elementOpenPhoto(
		not_null<PhotoData*> photo,
		FullMsgId context) override;
	void elementOpenDocument(
		not_null<DocumentData*> document,
		FullMsgId context,
		bool showInMediaView = false) override;
	bool elementScrollToLocalY(
		not_null<const HistoryView::Element*> view,
		int localTop) override;
	void elementCancelUpload(const FullMsgId &context) override;
	void elementShowTooltip(
		const TextWithEntities &text,
		Fn<void()> hiddenCallback) override;
	void elementShowHiddenSenderTooltip(
		FullMsgId itemId,
		const TextWithEntities &text) override;
	bool elementAnimationsPaused() override;
	bool elementHideReply(
		not_null<const HistoryView::Element*> view) override;
	bool elementShownUnread(
		not_null<const HistoryView::Element*> view) override;
	void elementSendBotCommand(
		const QString &command,
		const FullMsgId &context) override;
	void elementSearchInList(
		const QString &query,
		const FullMsgId &context) override;
	void elementHandleViaClick(not_null<UserData*> bot) override;
	HistoryView::ElementChatMode elementChatMode() override;
	not_null<Ui::PathShiftGradient*> elementPathShiftGradient() override;
	void elementReplyTo(const FullReplyTo &to) override;
	void elementStartInteraction(
		not_null<const HistoryView::Element*> view) override;
	void elementStartPremium(
		not_null<const HistoryView::Element*> view,
		HistoryView::Element *replacing) override;
	void elementCancelPremium(
		not_null<const HistoryView::Element*> view) override;
	void elementStartEffect(
		not_null<const HistoryView::Element*> view,
		HistoryView::Element *replacing) override;
	QString elementAuthorRank(
		not_null<const HistoryView::Element*> view) override;
	bool elementHideTopicButton(
		not_null<const HistoryView::Element*> view) override;
	HistoryView::GramReadLine *elementGramReadLine() override;

	~InnerWidget();

protected:
	void visibleTopBottomUpdated(
		int visibleTop,
		int visibleBottom) override;

	void paintEvent(QPaintEvent *e) override;
	void keyPressEvent(QKeyEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *e) override;
	void mouseDoubleClickEvent(QMouseEvent *e) override;
	void enterEventHook(QEnterEvent *e) override;
	void leaveEventHook(QEvent *e) override;
	void contextMenuEvent(QContextMenuEvent *e) override;
	bool eventHook(QEvent *e) override;

	// Resizes content and counts natural widget height for the desired width.
	int resizeGetHeight(int newWidth) override;

private:
	friend class Tgw::ListScroll;
	friend class Tgw::ListSelection;

	using Element = HistoryView::Element;
	enum class Direction {
		Up,
		Down,
	};
	enum class MouseAction {
		None,
		PrepareDrag,
		Dragging,
		Selecting,
	};
	enum class EnumItemsDirection {
		TopToBottom,
		BottomToTop,
	};
	using TextState = HistoryView::TextState;
	using CursorState = HistoryView::CursorState;
	using MessageSelection = HistoryView::MessageSelection;
	using PointState = HistoryView::PointState;
	using StateRequest = HistoryView::StateRequest;

	void mouseActionStart(const QPoint &screenPos, Qt::MouseButton button);
	void mouseActionUpdate(const QPoint &screenPos);
	void mouseActionFinish(const QPoint &screenPos, Qt::MouseButton button);
	void mouseActionCancel();
	void updateSelected();
	void performDrag();
	int itemTop(not_null<const Element*> view) const;
	void repaintItem(const Element *view);
	void repaintItem(const Element *view, QRect rect);
	void refreshItem(not_null<const Element*> view);
	void resizeItem(not_null<Element*> view);
	QPoint mapPointToItem(QPoint point, const Element *view) const;

	void showContextMenu(QContextMenuEvent *e, bool showFromTouch = false);
	void savePhotoToFile(not_null<PhotoData*> photo);
	void saveDocumentToFile(not_null<DocumentData*> document);
	void copyContextImage(not_null<PhotoData*> photo);
	void showStickerPackInfo(not_null<DocumentData*> document);
	void cancelContextDownload(not_null<DocumentData*> document);
	void showContextInFolder(not_null<DocumentData*> document);
	void openContextGif(FullMsgId itemId);
	void copyContextText(FullMsgId itemId);
	void copySelectedText();
	TextForMimeData getSelectedText() const;
	void suggestRestrictParticipant(
		not_null<PeerData*> participant,
		FullMsgId realId);
	void showUnbanMenu(
		not_null<Ui::PopupMenu*> parent,
		not_null<PeerData*> participant);
	void unbanParticipant(not_null<PeerData*> participant);
	void restrictParticipant(
		not_null<PeerData*> participant,
		ChatRestrictionsInfo oldRights,
		ChatRestrictionsInfo newRights);
	void restrictParticipantDone(
		not_null<PeerData*> participant,
		ChatRestrictionsInfo rights);
	void requestBanState(
		not_null<PeerData*> participant,
		Fn<void(std::optional<bool> banned)> done);
	void setParticipantBanned(not_null<PeerData*> participant, bool banned);
	[[nodiscard]] bool canRestrict() const;

	void requestAdmins();
	void checkPreloadMore();
	[[nodiscard]] int displayItemsAboveVisibleTop() const;
	void updateVisibleTopItem();
	void preloadMore(Direction direction);
	void requestNewEvents();
	void fetchNewEventsBatch(
		uint64 pollMinId,
		uint64 maxId,
		std::shared_ptr<QVector<MTPChannelAdminLogEvent>> accumulated);
	void flushNewEvents(const QVector<MTPChannelAdminLogEvent> &events);

	struct ScrollAnchor {
		Element *view = nullptr;
		int delta = 0;
		Tgw::ScrollSnapshot snapshot;
	};
	[[nodiscard]] ScrollAnchor captureScrollAnchor() const;
	[[nodiscard]] int computeScrollFromAnchor(
		const ScrollAnchor &anchor) const;
	void updateSize();
	void updateMinMaxIds();
	void updateEmptyText();
	void paintEmpty(QPainter &p, not_null<const Ui::ChatStyle*> st);
	void clearAfterFilterChange();
	void clearAndRequestLog();
	void addEvents(
		Direction direction,
		const QVector<MTPChannelAdminLogEvent> &events);
	enum class DisplayPointerScope {
		Transient,
		All,
	};
	void computeDeleteGroups();
	void rebuildDisplayItems();
	void clearDisplayItems(DisplayPointerScope pointerScope);
	void clearDisplayPointers(DisplayPointerScope pointerScope);
	[[nodiscard]] bool displayPointerMatches(
		const Element *view,
		DisplayPointerScope pointerScope) const;
	void toggleDeleteGroup(uint64 groupEventId);
	void expandGroupContaining(not_null<HistoryItem*> item);
	void jumpToMessageInLog(
		not_null<HistoryItem*> item,
		MessageHighlightId highlight);
	[[nodiscard]] int jumpTarget(
		not_null<Element*> view,
		const MessageHighlightId &highlight) const;
	OwnedItem createGroupSummaryItem(
		const DeleteGroup &group,
		bool expanded);
	void setupExpandButton(
		not_null<HistoryItem*> item,
		int hiddenCount,
		uint64 groupEventId);
	void clearExpandButtons();
	[[nodiscard]] Element *viewForItem(const HistoryItem *item);
	[[nodiscard]] bool myView(
		not_null<const HistoryView::Element*> view) const;

	void toggleScrollDateShown();
	void repaintScrollDateCallback();
	bool displayScrollDate() const;
	void scrollDateHide();
	void scrollDateCheck();
	void scrollDateHideByTimer();
	void scrollDateCheckDownward();

	// This function finds all history items that are displayed and calls template method
	// for each found message (in given direction) in the passed history with passed top offset.
	//
	// Method has "bool (*Method)(not_null<Element*> view, int itemtop, int itembottom)" signature
	// if it returns false the enumeration stops immediately.
	template <EnumItemsDirection direction, typename Method>
	void enumerateItems(Method method);

	// This function finds all userpics on the left that are displayed and calls template method
	// for each found userpic (from the top to the bottom) using enumerateItems() method.
	//
	// Method has "bool (*Method)(not_null<Element*> view, int userpicTop)" signature
	// if it returns false the enumeration stops immediately.
	template <typename Method>
	void enumerateUserpics(Method method);

	// This function finds all date elements that are displayed and calls template method
	// for each found date element (from the bottom to the top) using enumerateItems() method.
	//
	// Method has "bool (*Method)(not_null<HistoryItem*> item, int itemtop, int dateTop)" signature
	// if it returns false the enumeration stops immediately.
	template <typename Method>
	void enumerateDates(Method method);

	void touchEvent(QTouchEvent *e);
	void touchScrollUpdated(const QPoint &screenPos);
	void touchResetSpeed();
	void touchUpdateSpeed();
	void touchDeaccelerate(int32 elapsed);
	void onTouchSelect();
	void onTouchScrollTimer();

	const not_null<Window::SessionController*> _controller;
	const not_null<ChannelData*> _channel;
	const not_null<History*> _history;
	MTP::Sender _api;

	const std::unique_ptr<Ui::PathShiftGradient> _pathGradient;
	std::shared_ptr<Ui::ChatTheme> _theme;

	HistoryView::ElementHighlighter _highlighter;
	QPainterPath _highlightPathCache;

	std::vector<OwnedItem> _items;
	std::set<uint64> _eventIds;
	std::map<not_null<const HistoryItem*>, not_null<Element*>> _itemsByData;
	base::flat_map<not_null<const HistoryItem*>, TimeId> _itemDates;
	base::flat_set<FullMsgId> _animatedStickersPlayed;
	base::flat_map<not_null<PeerData*>, Ui::PeerUserpicView> _userpics;
	base::flat_map<not_null<PeerData*>, Ui::PeerUserpicView> _userpicsCache;
	base::flat_map<FullMsgId, MsgId> _realIdsForReport;
	base::flat_map<MsgId, not_null<HistoryItem*>> _itemsByRealMsgId;
	base::flat_map<PeerId, bool> _banStates;
	PeerData *_showUnbanFor = nullptr;

	// Delete event grouping.
	struct DisplayEntry {
		Element *view = nullptr;
		// Largest _items index covered by this entry (reverse layout).
		int topItemsIndex = 0;
	};
	std::vector<DisplayEntry> _displayItems;
	std::vector<DeleteGroup> _deleteGroups;
	std::set<uint64> _expandedGroups;
	std::vector<OwnedItem> _summaryItems;
	base::flat_map<not_null<const HistoryItem*>, uint64> _itemEventIds;
	base::flat_map<uint64, UserId> _eventAdminIds;
	base::flat_map<uint64, TimeId> _eventDates;
	// Old-edge eventId of each group from the previous pass; sticky boundary.
	base::flat_set<uint64> _previousDeleteGroupAnchors;
	base::flat_set<not_null<HistoryItem*>> _expandMarkupItems;
	Tgw::ScrollFlight _toggleFlight;
	Ui::Animations::Simple _toggleAnimation;
	Tgw::ScrollFlight _scrollToFlight;
	Ui::Animations::Simple _scrollToAnimation;
	bool _skipScrollRestore = false;
	bool _skipUnreadEventPrune = false;
	bool _beingDestroyed = false;

	int _itemsTop = 0;
	int _itemsWidth = 0;
	int _itemsHeight = 0;

	int _minHeight = 0;
	int _visibleTop = 0;
	int _visibleBottom = 0;
	Element *_visibleTopItem = nullptr;
	int _visibleTopFromItem = 0;
	int _visibleTopDisplayIndex = -1;

	bool _isChatWide = false;
	bool _scrollDateShown = false;
	Ui::Animations::Simple _scrollDateOpacity;
	SingleQueuedInvokation _scrollDateCheck;
	base::Timer _scrollDateHideTimer;
	Element *_scrollDateLastItem = nullptr;
	int _scrollDateLastItemTop = 0;
	bool _scrollDateAfterDayCrossing = false;

	// Up - max, Down - min.
	uint64 _maxId = 0;
	uint64 _minId = 0;
	mtpRequestId _preloadUpRequestId = 0;
	mtpRequestId _preloadDownRequestId = 0;
	mtpRequestId _newEventsRequestId = 0;
	base::Timer _newEventsTimer;
	rpl::variable<int> _newEventsCount = 0;
	base::flat_set<uint64> _unreadEventIds;

	// Don't load anything until the memento was read.
	bool _upLoaded = true;
	bool _downLoaded = true;
	bool _filterChanged = false;
	Ui::Text::String _emptyText;

	MouseAction _mouseAction = MouseAction::None;
	TextSelectType _mouseSelectType = TextSelectType::Letters;
	QPoint _dragStartPosition;
	QPoint _mousePosition;
	Element *_mouseActionItem = nullptr;
	CursorState _mouseCursorState = CursorState();
	TextState _mouseTextAnchor;
	bool _pressWasInactive = false;
	bool _overSenderUserpic = false;

	Element *_selectedItem = nullptr;
	MessageSelection _selectedTextSelection;
	bool _wasSelectedText = false; // was some text selected in current drag action
	Qt::CursorShape _cursor = style::cur_default;

	base::unique_qptr<Ui::PopupMenu> _menu;
	AntiSpamMenu::AntiSpamValidator _antiSpamValidator;

	QPoint _trippleClickPoint;
	base::Timer _trippleClickTimer;

	base::Timer _touchSelectTimer;
	base::Timer _touchScrollTimer;
	std::unique_ptr<Tgw::WidgetTouch> _widgetTouch;
	std::unique_ptr<Tgw::WidgetSelection> _widgetSelection;
	std::unique_ptr<HistoryView::ReplyButton::Manager> _comparisonButton;

	// Touch scroll support.
	bool _touchScroll = false;
	bool _touchSelect = false;
	bool _touchInProgress = false;
	QPoint _touchStart, _touchPrevPos, _touchPos;
	Ui::TouchScrollState _touchScrollState = Ui::TouchScrollState::Manual;
	bool _touchPrevPosValid = false;
	bool _touchWaitingAcceleration = false;
	QPoint _touchSpeed;
	crl::time _touchSpeedTime = 0;
	crl::time _touchAccelerationTime = 0;
	crl::time _touchTime = 0;

	FilterValue _filter;
	QString _searchQuery;
	std::vector<not_null<UserData*>> _admins;
	std::vector<not_null<UserData*>> _adminsCanEdit;
	Fn<void(FilterValue &&filter)> _showFilterCallback;

	rpl::event_stream<> _showSearchSignal;
	rpl::event_stream<int> _scrollToSignal;
	rpl::event_stream<> _cancelSignal;

};

} // namespace AdminLog
