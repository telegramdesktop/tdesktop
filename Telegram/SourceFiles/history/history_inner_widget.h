/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/timer.h"
#include "data/data_report.h"
#include "history/view/history_view_cursor_state.h"
#include "history/view/history_view_keyboard_text_selection.h"
#include "history/view/history_view_link_preview.h"
#include "history/view/history_view_top_bar_widget.h"
#include "history/view/history_view_touch_scroll.h"
#include "history/history_inner_widget_accessibility.h"
#include "history/history_message_selection.h"
#include "ui/controls/swipe_handler_data.h"
#include "ui/effects/animations.h"
#include "ui/effects/thanos_effect_controller.h"
#include "ui/widgets/elastic_scroll.h"
#include "ui/widgets/middle_click_autoscroll.h"
#include "ui/widgets/tooltip.h"
#include "ui/dragging_scroll_manager.h"
#include "ui/rp_widget.h"
#include "ui/userpic_view.h"

#include <QtGui/QPainterPath>

class QPainter;

struct ClickContext;
struct ClickHandlerContext;
struct HistorySelectedTextParts;

namespace Data {
struct Group;
} // namespace Data

namespace HistoryView {
class ElementDelegate;
class EmojiInteractions;
struct TextState;
struct SelectionModeResult;
struct StateRequest;
enum class CursorState : char;
enum class PointState : char;
enum class ElementChatMode : char;
class ElementOverlayHost;
class EmptyPainter;
class Element;
class GramReadLine;
class TranslateTracker;
class ReadMetricsTracker;
struct PinnedId;
struct SelectedQuote;
class AboutView;
class BotThreadButton;
} // namespace HistoryView

namespace HistoryView::Reactions {
class Manager;
struct ChosenReaction;
struct ButtonParameters;
} // namespace HistoryView::Reactions

namespace HistoryView::ReplyButton {
class Manager;
struct ButtonParameters;
} // namespace HistoryView::ReplyButton

namespace Tgw {
class ListSelection;
class ListTouch;
class WidgetSelection;
class WidgetTouch;
} // namespace Tgw

namespace Window {
class SessionController;
} // namespace Window

namespace Ui {
class ChatTheme;
class ChatStyle;
class ElasticScroll;
class PopupMenu;
struct ChatPaintContext;
class PathShiftGradient;
struct PeerUserpicView;
} // namespace Ui

namespace Dialogs::Ui {
using namespace ::Ui;
class VideoUserpic;
} // namespace Dialogs::Ui

class HistoryInner;
class HistoryMainElementDelegate;
class HistoryMainElementDelegateMixin {
public:
	void setCurrent(HistoryInner *widget) {
		_widget = widget;
	}

	virtual not_null<HistoryView::ElementDelegate*> delegate() = 0;
	virtual ~HistoryMainElementDelegateMixin();

private:
	friend class HistoryMainElementDelegate;

	HistoryMainElementDelegateMixin();

	HistoryInner *_widget = nullptr;

};

class HistoryWidget;
class HistoryInner
	: public Ui::RpWidget
	, public Ui::AbstractTooltipShower {
public:
	using Element = HistoryView::Element;

	HistoryInner(
		not_null<HistoryWidget*> historyWidget,
		not_null<Ui::ElasticScroll*> scroll,
		not_null<Window::SessionController*> controller,
		not_null<History*> history);
	~HistoryInner();

	// Accessibility.
	QAccessible::Role accessibilityRole() override {
		return QAccessible::Role::List;
	}
	Qt::FocusPolicy accessibilityFocusPolicy() override {
		return Qt::TabFocus;
	}
	Ui::AccessibilityState accessibilityState() const override;
	int accessibilityChildCount() const override;
	QString accessibilityChildName(int index) const override;
	QAccessible::State accessibilityChildState(int index) const override;
	QAccessible::Role accessibilityChildRole() const override;
	QAccessible::Role accessibilityChildRoleAt(int index) const override;
	QRect accessibilityChildRect(int index) const override;
	int accessibilityChildColumnCount(int row) const override;
	QAccessible::Role accessibilityChildSubItemRole() const override;
	QString accessibilityChildSubItemName(
		int row, int column) const override;
	QString accessibilityChildSubItemDescription(
		int row, int column) const override;
	QString accessibilityChildSubItemIdentifier(
		int row, int column) const override;
	bool accessibilityChildSupportsActions(int index) const override;
	quintptr accessibilityChildIdentity(int index) const override;
	int accessibilityChildIndexByIdentity(
		quintptr identity) const override;
	void accessibilityChildSetFocus(quintptr identity) override;
	void accessibilityChildActivate(quintptr identity) override;

	[[nodiscard]] Main::Session &session() const;
	[[nodiscard]] not_null<Ui::ChatTheme*> theme() const {
		return _theme.get();
	}

	Ui::ChatPaintContext preparePaintContext(const QRect &clip) const;

	using CollapseGap = Ui::CollapseGap;

	void messagesReceived(
		not_null<PeerData*> peer,
		const QVector<MTPMessage> &messages);
	void messagesReceivedDown(
		not_null<PeerData*> peer,
		const QVector<MTPMessage> &messages);

	[[nodiscard]] TextForMimeData getSelectedText() const;
	[[nodiscard]] Iv::RichPageBlocksSlice getSelectedRichBlocks() const;

	void touchScrollUpdated(const QPoint &screenPos);

	void setItemsRevealHeight(int revealHeight);
	void changeItemsRevealHeight(int revealHeight);
	void registerReadMetricsActivity(); // The user scrolled.
	void checkActivation();
	void recountHistoryGeometry(bool initial = false);
	void updateSize();
	void setShownPinned(HistoryItem *item);

	void repaintItem(const HistoryItem *item);
	void repaintItem(const Element *view);
	void repaintItem(const Element *view, QRect rect);

	[[nodiscard]] bool canCopySelected() const;
	[[nodiscard]] bool canDeleteSelected() const;

	[[nodiscard]] auto getSelectionState() const
		-> HistoryView::TopBarWidget::SelectedState;
	void clearSelected(bool onlyTextSelection = false);
	[[nodiscard]] MessageIdsList getSelectedItems() const;
	[[nodiscard]] MessageIdsList getSelectedForwardItems() const;
	[[nodiscard]] auto getSelectedEphemeral() const
		-> std::vector<not_null<HistoryItem*>>;
	[[nodiscard]] bool hasSelectedItems() const;
	[[nodiscard]] HistoryView::SelectionModeResult inSelectionMode() const;
	[[nodiscard]] HistoryView::SelectionModeResult inSelectionMode(
		const Element *view) const;
	[[nodiscard]] bool elementIntersectsRange(
		not_null<const Element*> view,
		int from,
		int till) const;
	void elementStartStickerLoop(not_null<const Element*> view);
	void elementShowPollResults(
		not_null<PollData*> poll,
		FullMsgId context);
	void elementShowAddPollOption(
		not_null<HistoryView::Element*> view,
		not_null<PollData*> poll,
		FullMsgId context,
		QRect optionRect);
	void elementSubmitAddPollOption(FullMsgId context);
	void hideElementOverlay();
	void elementOpenPhoto(
		not_null<PhotoData*> photo,
		FullMsgId context);
	void elementOpenDocument(
		not_null<DocumentData*> document,
		FullMsgId context,
		bool showInMediaView = false);
	void elementCancelUpload(const FullMsgId &context);
	void elementShowTooltip(
		const TextWithEntities &text,
		Fn<void()> hiddenCallback);
	void elementShowHiddenSenderTooltip(
		FullMsgId itemId,
		const TextWithEntities &text);
	bool elementAnimationsPaused();
	void elementSendBotCommand(
		const QString &command,
		const FullMsgId &context);
	void elementSearchInList(
		const QString &query,
		const FullMsgId &context);
	void elementHandleViaClick(not_null<UserData*> bot);
	HistoryView::ElementChatMode elementChatMode();
	not_null<Ui::PathShiftGradient*> elementPathShiftGradient();
	void elementReplyTo(const FullReplyTo &to);
	void elementStartInteraction(not_null<const Element*> view);
	void elementStartPremium(
		not_null<const Element*> view,
		Element *replacing);
	void elementCancelPremium(not_null<const Element*> view);
	void elementStartEffect(
		not_null<const Element*> view,
		Element *replacing);
	HistoryView::GramReadLine *elementGramReadLine();

	void startEffectOnRead(not_null<HistoryItem*> item);
	void updateBotInfo(bool recount = true);

	bool wasSelectedText() const;

	// updates history->scrollTopItem/scrollTopOffset
	void visibleAreaUpdated(int top, int bottom);

	int historyHeight() const;
	int historyScrollTop() const;
	int migratedTop() const;
	int historyTop() const;
	int historyDrawTop() const;

	void setChooseReportReason(Data::ReportInput reportInput);
	void clearChooseReportReason();
	void toggleRemoveFromUserpics(bool remove);

	// -1 if should not be visible, -2 if bad history()
	[[nodiscard]] int itemTop(const HistoryItem *item) const;
	[[nodiscard]] int itemTop(const Element *view) const;
	[[nodiscard]] Element *viewByItem(const HistoryItem *item) const;
	[[nodiscard]] QRect elementViewport(not_null<const Element*> view) const;
	bool scrollToElementLocalY(
		not_null<const Element*> view,
		int localTop);

	// Returns (view, offset-from-top).
	[[nodiscard]] std::pair<Element*, int> findViewForPinnedTracking(
		int top) const;

	void refreshAboutView(bool force = false);
	void notifyMigrateUpdated();

	// Ui::AbstractTooltipShower interface.
	QString tooltipText() const override;
	QPoint tooltipPos() const override;
	bool tooltipWindowActive() const override;

	void onParentGeometryChanged();
	bool consumeScrollAction(QPoint delta, Qt::ScrollPhase phase);

	[[nodiscard]] Fn<HistoryView::ElementDelegate*()> elementDelegateFactory(
		FullMsgId itemId) const;
	[[nodiscard]] ClickHandlerContext prepareClickHandlerContext(
		FullMsgId itemId) const;
	[[nodiscard]] ClickContext prepareClickContext(
		Qt::MouseButton button,
		FullMsgId itemId) const;

	[[nodiscard]] auto sendIntroSticker() const
		-> rpl::producer<not_null<DocumentData*>>;

	[[nodiscard]] static auto DelegateMixin()
	-> std::unique_ptr<HistoryMainElementDelegateMixin>;

protected:
	void focusInEvent(QFocusEvent *e) override;
	bool focusNextPrevChild(bool next) override;

	bool eventHook(QEvent *e) override; // calls touchEvent when necessary
	void touchEvent(QTouchEvent *e);
	void paintEvent(QPaintEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *e) override;
	void mouseDoubleClickEvent(QMouseEvent *e) override;
	void enterEventHook(QEnterEvent *e) override;
	void leaveEventHook(QEvent *e) override;
	void resizeEvent(QResizeEvent *e) override;
	void keyPressEvent(QKeyEvent *e) override;
	void contextMenuEvent(QContextMenuEvent *e) override;

private:
	friend class Tgw::ListSelection;
	friend class Tgw::ListTouch;

	[[nodiscard]] const std::vector<Element*> &accessibleElements() const;
	void invalidateAccessibleElements();
	[[nodiscard]] int accessibilityUnreadBarIndex() const;
	void toggleMessageSelection();
	void playPauseFocusedMedia();
	void setAccessibilityFocusedItem(int index, HistoryItem *item);
	void announceAccessibilityFocus(int index);
	void checkAnnounceFirstMessages();
	// Brings the accessible focus back onto a valid message - the cached one
	// where it is still in the list, the unread bar, or a fresh pick - and
	// tells whether it landed on one. Silent, so it can run while a focus
	// event the platform announces by itself is pending; the announcing
	// variant below is for the times when there is no such event.
	bool resolveAccessibilityFocusedChild();
	void announceAccessibilityFocusedChild();
	void applyAccessibilityFocus(int index, bool announceAlways);
	[[nodiscard]] auto computeActiveColumns(int row) const
		-> const std::vector<HistoryView::MessageSubItem> &;
	[[nodiscard]] auto accessibilitySubItemAt(int row, int column) const
		-> std::optional<HistoryView::MessageSubItem>;

	void onTouchSelect();
	void onTouchScrollTimer();
	void markReadMetricsStale();
	void refreshReadMetricsScreen();

	[[nodiscard]] static int SelectionViewOffset(
		not_null<const HistoryInner*> inner,
		not_null<const Element*> view);

	using ChosenReaction = HistoryView::Reactions::ChosenReaction;
	using VideoUserpic = Dialogs::Ui::VideoUserpic;
	using SelectedItems = base::flat_set<not_null<HistoryItem*>, std::less<>>;
	enum class MouseAction {
		None,
		PrepareDrag,
		Dragging,
		PrepareSelect,
		Selecting,
	};
	enum class SelectAction {
		Select,
		Deselect,
		Invert,
	};
	enum class EnumItemsDirection {
		TopToBottom,
		BottomToTop,
	};
	using CursorState = HistoryView::CursorState;
	using MessageSelection = HistoryView::MessageSelection;
	using PointState = HistoryView::PointState;
	using TextState = HistoryView::TextState;
	using StateRequest = HistoryView::StateRequest;
	struct RenderSelectionState {
		TextSelection selection;
		bool fullMessageSelected = false;
		const MessageSelection *messageSelection = nullptr;
	};

	// This function finds all history items that are displayed and calls template method
	// for each found message (in given direction) in the passed history with passed top offset.
	//
	// Method has "bool (*Method)(not_null<Element*> view, int itemtop, int itembottom)" signature
	// if it returns false the enumeration stops immediately.
	template <bool TopToBottom, typename Method>
	void enumerateItemsInHistory(History *history, int historytop, Method method);

	template <EnumItemsDirection direction, typename Method>
	void enumerateItems(Method method) {
		constexpr auto TopToBottom = (direction == EnumItemsDirection::TopToBottom);
		if (TopToBottom && _migrated) {
			enumerateItemsInHistory<TopToBottom>(_migrated, migratedTop(), method);
		}
		enumerateItemsInHistory<TopToBottom>(_history, historyTop(), method);
		if (!TopToBottom && _migrated) {
			enumerateItemsInHistory<TopToBottom>(_migrated, migratedTop(), method);
		}
	}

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
	// Method has "bool (*Method)(not_null<Element*> view, int itemtop, int dateTop)" signature
	// if it returns false the enumeration stops immediately.
	template <typename Method>
	void enumerateDates(Method method);

	// This function finds all forum thread bar elements that are displayed and calls template method
	// for each found date element (from the bottom to the top) using enumerateItems() method.
	//
	// Method has "bool (*Method)(not_null<Element*> view, int itemtop, int dateTop)" signature
	// if it returns false the enumeration stops immediately.
	template <typename Method>
	void enumerateForumThreadBars(Method method);

	void scrollDateCheck();
	void scrollDateHideByTimer();
	void scrollDateCheckDownward();
	bool canHaveFromUserpics() const;
	void mouseActionStart(
		const QPoint &screenPos,
		Qt::MouseButton button,
		bool fromTouch = false);
	void mouseActionUpdate();
	void mouseActionUpdate(const QPoint &screenPos);
	void mouseActionFinish(
		const QPoint &screenPos,
		Qt::MouseButton button,
		bool fromTouch = false);
	void mouseActionCancel();
	std::unique_ptr<QMimeData> prepareDrag();
	void performDrag();

	void paintEmpty(
		QPainter &p,
		not_null<const Ui::ChatStyle*> st,
		int width,
		int height);

	QPoint mapPointToItem(QPoint p, const Element *view) const;
	QPoint mapPointToItem(QPoint p, const HistoryItem *item) const;
	[[nodiscard]] not_null<HistoryItem*> lookupItemByPoint(
		QPoint point,
		not_null<Element*> view) const;
	[[nodiscard]] HistoryView::SelectedQuote selectedQuote(
		not_null<HistoryItem*> item) const;

	void showContextMenu(QContextMenuEvent *e, bool showFromTouch = false);
	void cancelContextDownload(not_null<DocumentData*> document);
	void openContextGif(FullMsgId itemId);
	void saveContextGif(FullMsgId itemId);
	void copyContextText(FullMsgId itemId);
	void showContextInFolder(not_null<DocumentData*> document);
	void savePhotoToFile(not_null<PhotoData*> photo);
	void saveDocumentToFile(
		FullMsgId contextId,
		not_null<DocumentData*> document);
	void copyContextImage(not_null<PhotoData*> photo, FullMsgId itemId);
	void showStickerPackInfo(not_null<DocumentData*> document);

	void itemRemoved(not_null<const HistoryItem*> item);
	void viewRemoved(not_null<const Element*> view);

	void touchResetSpeed();
	void touchUpdateSpeed();
	void touchDeaccelerate(int32 elapsed);

	void adjustCurrent(int32 y) const;
	void adjustCurrent(int32 y, History *history) const;
	Element *prevItem(Element *item);
	Element *nextItem(Element *item);
	[[nodiscard]] bool hasSelectedText() const;
	void clearTextSelection();
	void setTextSelection(
		not_null<Element*> view,
		MessageSelection selection);
	[[nodiscard]] TextSelection getSelectedTextRange(
		not_null<HistoryItem*> item) const;
	[[nodiscard]] MessageSelection getSelectedTextSelection(
		not_null<HistoryItem*> item) const;
	[[nodiscard]] HistorySelectedTextParts getSelectedTextParts() const;
	[[nodiscard]] bool isPressInSelectedText(
		not_null<const Element*> view,
		TextState state) const;
	[[nodiscard]] auto selectedItemsForExport() const
		-> std::vector<not_null<HistoryItem*>>;
	void updateDragSelection(Element *dragSelFrom, Element *dragSelTo, bool dragSelecting);
	RenderSelectionState itemRenderSelection(
		not_null<Element*> view,
		int selfromy,
		int seltoy) const;
	RenderSelectionState computeRenderSelection(
		not_null<const SelectedItems*> selected,
		not_null<Element*> view) const;

	void toggleScrollDateShown();
	void repaintScrollDateCallback();
	bool displayScrollDate() const;
	void scrollDateHide();
	void keepScrollDateForNow();

	void applyDragSelection();
	void applyDragSelection(not_null<SelectedItems*> toItems) const;
	void addSelectionRange(
		not_null<SelectedItems*> toItems,
		not_null<History*> history,
		int fromblock,
		int fromitem,
		int toblock,
		int toitem) const;
	bool isSelected(
		not_null<SelectedItems*> toItems,
		not_null<HistoryItem*> item) const;
	bool isSelectedGroup(
		not_null<SelectedItems*> toItems,
		not_null<const Data::Group*> group) const;
	bool isSelectedAsGroup(
		not_null<SelectedItems*> toItems,
		not_null<HistoryItem*> item) const;
	bool goodForSelection(
		not_null<SelectedItems*> toItems,
		not_null<HistoryItem*> item,
		int &totalCount) const;
	void addToSelection(
		not_null<SelectedItems*> toItems,
		not_null<HistoryItem*> item) const;
	void removeFromSelection(
		not_null<SelectedItems*> toItems,
		not_null<HistoryItem*> item) const;
	void changeSelection(
		not_null<SelectedItems*> toItems,
		not_null<HistoryItem*> item,
		SelectAction action) const;
	void changeSelectionAsGroup(
		not_null<SelectedItems*> toItems,
		not_null<HistoryItem*> item,
		SelectAction action) const;
	void changeAccessibilitySelection(int index, SelectAction action);
	void extendAccessibilitySelection(int oldIndex, int newIndex);
	void forwardItem(FullMsgId itemId);
	void forwardAsGroup(FullMsgId itemId);
	void deleteItem(not_null<HistoryItem*> item);
	void deleteItem(FullMsgId itemId);
	void deleteAsGroup(FullMsgId itemId);
	void reportItem(FullMsgId itemId);
	void reportAsGroup(FullMsgId itemId);
	void blockSenderItem(FullMsgId itemId);
	void blockSenderAsGroup(FullMsgId itemId);
	void copySelectedText(bool withImageText = false);
	void editCaptionUploadLayer(not_null<HistoryItem*> item);

	[[nodiscard]] auto reactionButtonParameters(
		not_null<const Element*> view,
		QPoint position,
		const HistoryView::TextState &reactionState) const
	-> HistoryView::Reactions::ButtonParameters;
	[[nodiscard]] auto replyButtonParameters(
		not_null<const Element*> view,
		QPoint position,
		const HistoryView::TextState &replyState) const
	-> HistoryView::ReplyButton::ButtonParameters;
	void toggleFavoriteReaction(not_null<Element*> view) const;
	void reactionChosen(const ChosenReaction &reaction);

	void setupSharingDisallowed();
	void setupSwipeReplyAndBack();
	[[nodiscard]] bool hasCopyRestriction(HistoryItem *item = nullptr) const;
	[[nodiscard]] bool hasCopyMediaRestriction(
		not_null<HistoryItem*> item) const;
	bool showCopyRestriction(HistoryItem *item = nullptr);
	bool showCopyMediaRestriction(not_null<HistoryItem*> item);
	[[nodiscard]] bool hasCopyRestrictionForSelected() const;
	bool showCopyRestrictionForSelected();
	[[nodiscard]] bool hasSelectRestriction() const;

	VideoUserpic *validateVideoUserpic(not_null<PeerData*> peer);

	// Does any of the shown histories has this flag set.
	bool hasPendingResizedItems() const;

	int _accessibilityFocusedIndex = -1;
	HistoryItem *_accessibilityFocusedItem = nullptr;
	HistoryItem *_accessibilitySelectionAnchor = nullptr;
	bool _announceFirstMessages = false;
	mutable base::flat_map<
		not_null<const HistoryItem*>,
		quintptr> _accessibilityIdentities;
	mutable quintptr _accessibilityIdentityCounter = 0;
	mutable std::optional<std::vector<Element*>> _accessibleElements;
	mutable const Element *_accessibilityUnreadBar = nullptr;
	mutable int _accessibilityUnreadBarIndex = -1;
	mutable const HistoryView::Element *_activeColumnsView = nullptr;
	mutable std::vector<HistoryView::MessageSubItem> _activeColumns;

	const not_null<HistoryWidget*> _widget;
	const not_null<Ui::ElasticScroll*> _scroll;
	const not_null<Window::SessionController*> _controller;
	const not_null<PeerData*> _peer;
	const not_null<History*> _history;
	const not_null<HistoryView::ElementDelegate*> _elementDelegate;
	const std::unique_ptr<HistoryView::EmojiInteractions> _emojiInteractions;
	std::shared_ptr<Ui::ChatTheme> _theme;

	History *_migrated = nullptr;
	int _contentWidth = 0;
	int _historyMarginTop = 0;
	int _historyMarginBottom = 0;
	int _revealHeight = 0;
	int _forumThreadBarWidth = 0;
	Ui::PeerUserpicView _forumThreadBarUserpicView;

	// Save visible area coords for painting / pressing userpics.
	int _visibleAreaTop = 0;
	int _visibleAreaBottom = 0;

	// With migrated history we perhaps do not need to display
	// the first _history message date (just skip it by height).
	int _historySkipHeight = 0;

	FullMsgId _prependAnchorId;
	int _prependAnchorDateHeight = 0;

	std::unique_ptr<HistoryView::AboutView> _aboutView;
	std::unique_ptr<HistoryView::BotThreadButton> _botThreadButton;
	std::unique_ptr<HistoryView::EmptyPainter> _emptyPainter;
	std::unique_ptr<HistoryView::TranslateTracker> _translateTracker;
	std::unique_ptr<HistoryView::ReadMetricsTracker> _readMetricsTracker;
	bool _readMetricsStale = false;
	rpl::event_stream<not_null<DocumentData*>> _sendIntroSticker;

	mutable History *_curHistory = nullptr;
	mutable int _curBlock = 0;
	mutable int _curItem = 0;

	style::cursor _cursor = style::cur_default;
	SelectedItems _selected;
	HistoryItem *_selectedTextItem = nullptr;
	MessageSelection _selectedTextSelection;
	TextForMimeData _selectedText;
	HistoryView::KeyboardTextSelection _keyboardTextSelection;
	std::optional<Data::ReportInput> _chooseForReportReason;

	const std::unique_ptr<Ui::PathShiftGradient> _pathGradient;
	std::unique_ptr<HistoryView::GramReadLine> _gramReadLine;
	QPainterPath _highlightPathCache;
	bool _isChatWide = false;
	bool _removeFromUserpics = false;

	base::flat_set<not_null<const HistoryItem*>> _animatedStickersPlayed;
	base::flat_map<not_null<PeerData*>, Ui::PeerUserpicView> _userpics;
	base::flat_map<not_null<PeerData*>, Ui::PeerUserpicView> _userpicsCache;
	base::flat_map<MsgId, Ui::PeerUserpicView> _hiddenSenderUserpics;
	base::flat_map<
		not_null<PeerData*>,
		std::unique_ptr<VideoUserpic>> _videoUserpics;

	std::unique_ptr<HistoryView::Reactions::Manager> _reactionsManager;
	rpl::variable<HistoryItem*> _reactionsItem;
	std::unique_ptr<HistoryView::ReplyButton::Manager> _replyButtonManager;
	HistoryItem *_pinnedItem = nullptr;

	HistoryView::LinkPreview _linkPreview;
	MouseAction _mouseAction = MouseAction::None;
	TextSelectType _mouseSelectType = TextSelectType::Letters;
	QPoint _dragStartPosition;
	QPoint _mousePosition;
	HistoryItem *_mouseActionItem = nullptr;
	HistoryItem *_dragStateItem = nullptr;
	CursorState _mouseCursorState = CursorState();
	TextState _mouseTextAnchor;
	bool _mouseActive = false;
	bool _dragStateUserpic = false;
	bool _pressWasInactive = false;
	bool _recountedAfterPendingResizedItems = false;
	bool _useCornerReply = false;
	bool _useCornerReaction = false;
	bool _acceptsHorizontalScroll = false;
	bool _horizontalScrollLocked = false;

	QPoint _trippleClickPoint;
	base::Timer _trippleClickTimer;

	Element *_dragSelFrom = nullptr;
	Element *_dragSelTo = nullptr;
	bool _dragSelecting = false;
	bool _wasSelectedText = false; // was some text selected in current drag action

	mutable bool _lastInSelectionMode = false;
	mutable Ui::Animations::Simple _inSelectionModeAnimation;

	// scroll by touch support (at least Windows Surface tablets)
	bool _touchScroll = false;
	bool _touchSelect = false;
	bool _touchInProgress = false;
	QPoint _touchStart, _touchPrevPos, _touchPos;
	rpl::variable<bool> _touchMaybeSelecting;
	base::Timer _touchSelectTimer;
	std::unique_ptr<Tgw::WidgetTouch> _widgetTouch;
	std::unique_ptr<Tgw::WidgetSelection> _widgetSelection;

	Ui::DraggingScrollManager _selectScroll;

	rpl::variable<bool> _sharingDisallowed = false;

	Ui::TouchScrollState _touchScrollState = Ui::TouchScrollState::Manual;
	bool _touchPrevPosValid = false;
	bool _touchWaitingAcceleration = false;
	QPoint _touchSpeed;
	crl::time _touchSpeedTime = 0;
	crl::time _touchAccelerationTime = 0;
	crl::time _touchTime = 0;
	base::Timer _touchScrollTimer;
	HistoryView::TouchScroll _touchElastic;
	Ui::MiddleClickAutoscroll _middleClickAutoscroll;

	Ui::Controls::SwipeContextData _gestureHorizontal;
	Ui::Controls::SwipeBackResult _swipeBackData;

	// _menu must be destroyed before _whoReactedMenuLifetime.
	rpl::lifetime _whoReactedMenuLifetime;
	base::unique_qptr<Ui::PopupMenu> _menu;

	bool _scrollDateShown = false;
	Ui::Animations::Simple _scrollDateOpacity;
	SingleQueuedInvokation _scrollDateCheck;
	base::Timer _scrollDateHideTimer;
	Element *_scrollDateLastItem = nullptr;
	int _scrollDateLastItemTop = 0;
	bool _scrollDateAfterDayCrossing = false;
	ClickHandlerPtr _scrollDateLink;
	ClickHandlerPtr _forumThreadBarLink;

	[[nodiscard]] HistoryView::ElementOverlayHost &ensureOverlayHost();
	std::unique_ptr<HistoryView::ElementOverlayHost> _overlayHost;

	void setupThanosEffect();
	void collapseGapsUpdated();
	[[nodiscard]] const std::vector<CollapseGap> &collapseGaps() const;

	std::unique_ptr<Ui::ThanosEffectController> _thanosController;

};

[[nodiscard]] bool CanSendReply(not_null<const HistoryItem*> item);
