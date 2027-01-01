/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/timer.h"
#include "data/data_messages.h"
#include "data/data_report.h"
#include "history/view/history_view_cursor_state.h"
#include "history/view/history_view_element.h"
#include "history/view/history_view_keyboard_text_selection.h"
#include "history/view/history_view_link_preview.h"
#include "history/view/history_view_touch_scroll.h"
#include "history/history_inner_widget_accessibility.h"
#include "history/history_view_highlight_manager.h"
#include "history/history_view_top_toast.h"
#include "mtproto/sender.h"
#include "tgw/tgw_scroll.h"
#include "ui/controls/swipe_handler.h"
#include "ui/effects/animations.h"
#include "ui/effects/message_sending_history.h"
#include "ui/effects/thanos_effect_controller.h"
#include "ui/widgets/middle_click_autoscroll.h"
#include "ui/widgets/tooltip.h"
#include "ui/dragging_scroll_manager.h"
#include "ui/rp_widget.h"

class QPainter;

struct ClickHandlerContext;
struct HistorySelectedTextParts;

namespace Api {
struct ReadMetricTag;
} // namespace Api

namespace Main {
class Session;
} // namespace Main

namespace Ui {
class Show;
class PopupMenu;
class ChatTheme;
class ElasticScroll;
class PlainShadow;
struct ChatPaintContext;
struct ChatPaintContextArgs;
enum class TouchScrollState;
struct PeerUserpicView;
class MessageSendingAnimationController;
struct MessageSendingReveal;
} // namespace Ui

namespace Dialogs::Ui {
using namespace ::Ui;
class VideoUserpic;
} // namespace Dialogs::Ui

namespace Window {
class SectionWidget;
class SessionController;
} // namespace Window

namespace Data {
struct Group;
struct Reaction;
struct AllowedReactions;
struct ReactionId;
} // namespace Data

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
struct SectionShow;
} // namespace Window

namespace HistoryView {

class AboutView;
class BotThreadButton;
struct TextState;
struct StateRequest;
class ElementOverlayHost;
class EmojiInteractions;
class TranslateTracker;
class ReadMetricsTracker;
enum class CursorState : char;
enum class PointState : char;
enum class Context : char;

enum class CopyRestrictionType : char {
	None,
	Group,
	Channel,
	User,
};

struct SelectedItem {
	explicit SelectedItem(FullMsgId msgId) : msgId(msgId) {
	}

	FullMsgId msgId;
	bool canDelete = false;
	bool canForward = false;
	bool canSendNow = false;
	bool canReschedule = false;
	bool ephemeral = false;
};

struct MessagesBar {
	Element *element = nullptr;
	bool hidden = false;
	bool focus = false;
};

struct MessagesBarData {
	MessagesBar bar;
	rpl::producer<QString> text;
};

using SelectedItems = std::vector<SelectedItem>;

class ListDelegate {
public:
	virtual Context listContext() = 0;
	virtual bool listScrollTo(int top, bool syntetic = true) = 0;
	virtual void listCancelRequest() = 0;
	virtual void listDeleteRequest() = 0;
	virtual void listTryProcessKeyInput(not_null<QKeyEvent*> e) = 0;
	virtual rpl::producer<Data::MessagesSlice> listSource(
		Data::MessagePosition aroundId,
		int limitBefore,
		int limitAfter) = 0;
	virtual bool listAllowsMultiSelect() = 0;
	virtual bool listIsItemGoodForSelection(not_null<HistoryItem*> item) = 0;
	virtual bool listIsLessInOrder(
		not_null<HistoryItem*> first,
		not_null<HistoryItem*> second) = 0;
	virtual void listSelectionChanged(SelectedItems &&items) = 0;
	virtual void listTextSelectionUpdated() {
	}
	virtual void listMarkReadTill(not_null<HistoryItem*> item) = 0;
	virtual void listItemsAddedToEnd(
		const std::vector<not_null<Element*>> &,
		int) {
	}
	virtual void listMarkContentsRead(
		const base::flat_set<not_null<HistoryItem*>> &items) = 0;
	virtual bool listAllowsReadEffect(not_null<const Element*>) {
		return false;
	}
	virtual MessagesBarData listMessagesBar(
		const std::vector<not_null<Element*>> &elements,
		bool markLastAsRead) = 0;
	virtual void listContentRefreshed() = 0;
	virtual void listUpdateDateLink(
		ClickHandlerPtr &link,
		not_null<Element*> view) = 0;
	virtual bool listElementHideReply(not_null<const Element*> view) = 0;
	virtual bool listElementShownUnread(not_null<const Element*> view) = 0;
	virtual bool listElementCanReadTill(not_null<const Element*> view);
	virtual bool listIsGoodForAroundPosition(
		not_null<const Element*> view) = 0;
	virtual void listSendBotCommand(
		const QString &command,
		const FullMsgId &context) = 0;
	virtual void listSearch(
		const QString &query,
		const FullMsgId &context) = 0;
	virtual void listHandleViaClick(not_null<UserData*> bot) = 0;
	virtual not_null<Ui::ChatTheme*> listChatTheme() = 0;
	virtual CopyRestrictionType listCopyRestrictionType(
		HistoryItem *item) = 0;
	CopyRestrictionType listCopyRestrictionType() {
		return listCopyRestrictionType(nullptr);
	}
	virtual CopyRestrictionType listCopyMediaRestrictionType(
		not_null<HistoryItem*> item) = 0;
	virtual CopyRestrictionType listSelectRestrictionType() = 0;
	virtual auto listAllowedReactionsValue()
		-> rpl::producer<Data::AllowedReactions> = 0;
	virtual void listShowPremiumToast(not_null<DocumentData*> document) = 0;
	virtual void listOpenPhoto(
		not_null<PhotoData*> photo,
		FullMsgId context) = 0;
	virtual void listOpenDocument(
		not_null<DocumentData*> document,
		FullMsgId context,
		bool showInMediaView) = 0;
	virtual void listPaintEmpty(
		QPainter &p,
		const Ui::ChatPaintContext &context) = 0;
	virtual QString listElementAuthorRank(not_null<const Element*> view) = 0;
	virtual bool listElementHideTopicButton(not_null<const Element*> view) = 0;
	virtual History *listTranslateHistory() = 0;
	virtual void listAddTranslatedItems(
		not_null<TranslateTracker*> tracker) = 0;
	virtual Api::ReadMetricTag listReadMetricTag(not_null<HistoryItem*> item);

	// Methods that use Window::SessionController by default.
	virtual not_null<Window::SessionController*> listWindow() = 0;

	// Some delegates (like the chat preview menu item) are shown without
	// a Window::SessionController, they override this to return nullptr,
	// and window-dependent features are skipped for them.
	[[nodiscard]] virtual Window::SessionController *listWindowOrNull() {
		return listWindow();
	}
	virtual not_null<QWidget*> listEmojiInteractionsParent() = 0;
	virtual not_null<const Ui::ChatStyle*> listChatStyle() = 0;
	virtual rpl::producer<bool> listChatWideValue() = 0;
	virtual std::unique_ptr<Reactions::Manager> listMakeReactionsManager(
		QWidget *wheelEventsTarget,
		Fn<void(QRect)> update) = 0;
	virtual void listVisibleAreaUpdated() = 0;
	virtual std::shared_ptr<Ui::Show> listUiShow() = 0;
	virtual void listShowPollResults(
		not_null<PollData*> poll,
		FullMsgId context) = 0;
	virtual void listCancelUploadLayer(not_null<HistoryItem*> item) = 0;
	virtual bool listAnimationsPaused() = 0;
	virtual auto listSendingAnimation()
		-> Ui::MessageSendingAnimationController* = 0;
	virtual Ui::ChatPaintContext listPreparePaintContext(
		Ui::ChatPaintContextArgs &&args) = 0;
	virtual bool listMarkingContentRead() = 0;
	virtual bool listIgnorePaintEvent(QWidget *w, QPaintEvent *e) = 0;
	virtual bool listShowReactPremiumError(
		not_null<HistoryItem*> item,
		const Data::ReactionId &id) = 0;
	virtual base::unique_qptr<Ui::PopupMenu> listFillSenderUserpicMenu(
		PeerId userpicPeerId) = 0;
	virtual void listWindowSetInnerFocus() = 0;
	virtual bool listAllowsDragForward() = 0;
	virtual void listLaunchDrag(
		std::unique_ptr<QMimeData> data,
		Fn<void()> finished) = 0;
	virtual PreviewDestination listSendDestination() { return {}; }
	virtual Ui::ElasticScroll *listScrollArea() const { return nullptr; }
	virtual bool listThanosEffectEnabled() const { return true; }
	virtual bool listShowForumThreadBars() const { return false; }
	virtual AboutView *listAboutView() { return nullptr; }
	virtual bool listInvertedOrder() { return false; }
	virtual rpl::producer<bool> listBubblelessIncomingValue() {
		return rpl::single(false);
	}

};

class WindowListDelegate : public ListDelegate {
public:
	enum class PlainMode : uchar {
		Unsupported,
		Supported,
	};

	explicit WindowListDelegate(
		not_null<Window::SessionController*> window,
		PlainMode plainMode = PlainMode::Unsupported);

	not_null<Window::SessionController*> listWindow() override;
	not_null<QWidget*> listEmojiInteractionsParent() override;
	not_null<const Ui::ChatStyle*> listChatStyle() override;
	rpl::producer<bool> listChatWideValue() override;
	std::unique_ptr<Reactions::Manager> listMakeReactionsManager(
		QWidget *wheelEventsTarget,
		Fn<void(QRect)> update) override;
	void listVisibleAreaUpdated() override;
	std::shared_ptr<Ui::Show> listUiShow() override;
	void listShowPollResults(
		not_null<PollData*> poll,
		FullMsgId context) override;
	void listCancelUploadLayer(not_null<HistoryItem*> item) override;
	bool listAnimationsPaused() override;
	Ui::MessageSendingAnimationController *listSendingAnimation() override;
	Ui::ChatPaintContext listPreparePaintContext(
		Ui::ChatPaintContextArgs &&args) override;
	bool listMarkingContentRead() override;
	bool listIgnorePaintEvent(QWidget *w, QPaintEvent *e) override;
	bool listShowReactPremiumError(
		not_null<HistoryItem*> item,
		const Data::ReactionId &id) override;
	base::unique_qptr<Ui::PopupMenu> listFillSenderUserpicMenu(
		PeerId userpicPeerId) override;
	void listWindowSetInnerFocus() override;
	bool listAllowsDragForward() override;
	void listLaunchDrag(
		std::unique_ptr<QMimeData> data,
		Fn<void()> finished) override;
	rpl::producer<bool> listBubblelessIncomingValue() override;

protected:
	void applyChatStyle(const std::shared_ptr<Ui::ChatTheme> &theme);
	void refreshChatStyle(const std::shared_ptr<Ui::ChatTheme> &theme);
	[[nodiscard]] QPixmap grabWithChatStyle(
		not_null<Window::SectionWidget*> section,
		const std::shared_ptr<Ui::ChatTheme> &theme);
	void paintChatBackground(
		not_null<Window::SectionWidget*> section,
		not_null<Ui::ChatTheme*> theme,
		QRect clip) const;
	void updateBottomShadow(
		base::unique_qptr<Ui::PlainShadow> &shadow,
		not_null<Window::SectionWidget*> section,
		QRect scroll) const;

private:
	[[nodiscard]] bool plain() const;

	const not_null<Window::SessionController*> _window;
	const PlainMode _plainMode = PlainMode::Unsupported;
	bool _chatStyleApplied = false;

};

struct SelectionData {
	bool canDelete = false;
	bool canForward = false;
	bool canSendNow = false;
	bool canReschedule = false;
	bool ephemeral = false;
};

using SelectedMap = base::flat_map<
	FullMsgId,
	SelectionData,
	std::less<>>;

class ListMemento {
public:
	struct ScrollTopState {
		Data::MessagePosition item;
		int shift = 0;
	};

	explicit ListMemento(
		Data::MessagePosition position = Data::UnreadMessagePosition)
	: _aroundPosition(position) {
	}
	void setAroundPosition(Data::MessagePosition position) {
		_aroundPosition = position;
	}
	Data::MessagePosition aroundPosition() const {
		return _aroundPosition;
	}
	void setIdsLimit(int limit) {
		_idsLimit = limit;
	}
	int idsLimit() const {
		return _idsLimit;
	}
	void setScrollTopState(ScrollTopState state) {
		_scrollTopState = state;
	}
	ScrollTopState scrollTopState() const {
		return _scrollTopState;
	}

private:
	Data::MessagePosition _aroundPosition;
	ScrollTopState _scrollTopState;
	int _idsLimit = 0;

};

class ListWidget final
	: public Ui::RpWidget
	, public ElementDelegate
	, public Ui::AbstractTooltipShower {
public:
	ListWidget(
		QWidget *parent,
		not_null<Main::Session*> session,
		not_null<ListDelegate*> delegate);

	[[nodiscard]] Main::Session &session() const;
	[[nodiscard]] not_null<Window::SessionController*> controller() const;
	[[nodiscard]] Window::SessionController *controllerOrNull() const;
	[[nodiscard]] not_null<ListDelegate*> delegate() const;

	// Set the correct scroll position after being resized.
	void restoreScrollPosition();

	void resizeToWidth(int newWidth, int minHeight);
	void shiftScrollBaseline(int delta);
	void liftItemReveal(not_null<HistoryItem*> item, int lift);

	// While a message sent to this list lands, keep the list at its very
	// bottom (or let it get there), until it settles or the user scrolls.
	void armSendingLanding(not_null<HistoryItem*> item);
	void sendingLandingUserScroll();
	[[nodiscard]] bool sendingLandingAtBottom() const;
	[[nodiscard]] bool processSendingLandingWheel(not_null<QWheelEvent*> e);

	void saveState(not_null<ListMemento*> memento);
	void restoreState(not_null<ListMemento*> memento);
	std::optional<int> scrollTopForPosition(
		Data::MessagePosition position) const;
	[[nodiscard]] Fn<Element*(const HistoryItem*)> viewLookup() const;
	Element *viewByPosition(Data::MessagePosition position) const;
	std::optional<int> scrollTopForView(not_null<Element*> view) const;
	[[nodiscard]] bool animatedScrolling() const;
	bool isAbovePosition(Data::MessagePosition position) const;
	bool isBelowPosition(Data::MessagePosition position) const;
	void highlightMessage(
		FullMsgId itemId,
		const MessageHighlightId &highlight);

	void showAtPosition(
		Data::MessagePosition position,
		const Window::SectionShow &params,
		Fn<void(bool found)> done = nullptr);
	void showAtPositionKept(
		Data::MessagePosition position,
		const Window::SectionShow &params,
		Fn<int()> roomAbove,
		Fn<void(bool found)> done);
	[[nodiscard]] bool keepsPosition() const;
	void refreshViewer();
	void overrideInitialScroll(Fn<bool()> callback);

	[[nodiscard]] TextForMimeData getSelectedText() const;
	[[nodiscard]] Iv::RichPageBlocksSlice getSelectedRichBlocks() const;
	[[nodiscard]] bool canCopySelected() const;
	void copySelectedText(bool withImageText = false);
	[[nodiscard]] MessageIdsList getSelectedIds() const;
	[[nodiscard]] SelectedItems getSelectedItems() const;
	[[nodiscard]] TextSelection getSelectedTextRange(
		not_null<HistoryItem*> item) const;
	[[nodiscard]] MessageSelection getSelectedTextSelection(
		not_null<HistoryItem*> item) const;
	[[nodiscard]] bool hasWidgetSelection(
		not_null<const HistoryItem*> item) const;
	void clearSelected();
	void clearTextSelection();
	void cancelSelection();
	[[nodiscard]] bool wasSelectedText() const;
	void selectItem(not_null<HistoryItem*> item);
	void selectItemAsGroup(not_null<HistoryItem*> item);
	void selectItemsUpTo(not_null<HistoryItem*> item);
	[[nodiscard]] bool canSelectItemsUpTo(
		not_null<HistoryItem*> item) const;
	void showEditCaptionUploadLayer(not_null<HistoryItem*> item);
	void setChooseReportReason(Data::ReportInput reportInput);
	void clearChooseReportReason();

	void touchScrollUpdated(const QPoint &screenPos);
	[[nodiscard]] rpl::producer<bool> touchMaybeSelectingValue() const;
	[[nodiscard]] Ui::Controls::SwipeHandoff touchSwipeHandoff();

	[[nodiscard]] std::optional<int> skippedAtTop() const;
	[[nodiscard]] std::optional<int> skippedAtBottom() const;
	[[nodiscard]] bool atNewestEdge() const;
	[[nodiscard]] bool loadedAtTopKnown() const;
	[[nodiscard]] bool loadedAtTop() const;
	[[nodiscard]] bool loadedAtBottomKnown() const;
	[[nodiscard]] bool loadedAtBottom() const;
	[[nodiscard]] bool appendToEnd(not_null<HistoryItem*> item);
	struct InjectAfterLookup {
		HistoryItem *after = nullptr;
		bool ranOffEnd = false;
	};
	[[nodiscard]] InjectAfterLookup lookupInjectAfter(
		HistoryItem *anchor,
		int minCount,
		int minHeight) const;
	[[nodiscard]] bool insertAfter(
		not_null<HistoryItem*> after,
		not_null<HistoryItem*> item);
	void scrollToCurrentVoiceMessage(FullMsgId fromId, FullMsgId toId);
	[[nodiscard]] bool isEmpty() const;

	[[nodiscard]] bool markingContentsRead() const;
	[[nodiscard]] bool markingMessagesRead() const;
	[[nodiscard]] bool countingReads() const;
	void showFinished();
	void checkActivation();
	void refreshReadMetricTags();
	void clearUnreadBar();
	void checkUnreadBarCreation(bool markLastAsRead = false);

	[[nodiscard]] bool hasCopyRestriction(HistoryItem *item = nullptr) const;
	[[nodiscard]] bool hasCopyMediaRestriction(
		not_null<HistoryItem*> item) const;
	[[nodiscard]] bool showCopyRestriction(HistoryItem *item = nullptr);
	[[nodiscard]] bool showCopyMediaRestriction(not_null<HistoryItem*> item);
	[[nodiscard]] bool hasCopyRestrictionForSelected() const;
	[[nodiscard]] bool showCopyRestrictionForSelected();
	[[nodiscard]] bool hasSelectRestriction() const;
	[[nodiscard]] Element *lookupItemByY(int y) const;
	[[nodiscard]] not_null<HistoryItem*> lookupItemByPoint(
		QPoint point,
		not_null<Element*> view) const;
	[[nodiscard]] bool canConsumeHorizontalScroll(
		QPoint position,
		int delta) const;
	[[nodiscard]] bool hasVisibleSimilarChannels() const;
	[[nodiscard]] bool unreadBelowVisibleBottom(
		not_null<History*> history,
		MsgId readTill) const;
	bool consumeScrollAction(
		QPoint delta,
		Qt::ScrollPhase phase,
		std::optional<QPoint> globalPosition = {});

	[[nodiscard]] std::pair<Element*, int> findViewForPinnedTracking(
		int top) const;
	[[nodiscard]] ClickHandlerContext prepareClickHandlerContext(
		FullMsgId id);
	[[nodiscard]] ClickContext prepareClickContext(
		Qt::MouseButton button,
		FullMsgId itemId);

	// AbstractTooltipShower interface
	QString tooltipText() const override;
	QPoint tooltipPos() const override;
	bool tooltipWindowActive() const override;

	struct ReplyToMessageRequest {
		FullReplyTo to;
		bool forceAnotherChat = false;
	};
	[[nodiscard]] rpl::producer<FullMsgId> editMessageRequested() const;
	void editMessageRequestNotify(FullMsgId item) const;
	[[nodiscard]] bool lastMessageEditRequestNotify() const;
	[[nodiscard]] auto replyToMessageRequested() const
		-> rpl::producer<ReplyToMessageRequest>;
	void replyToMessageRequestNotify(
		FullReplyTo to,
		bool forceAnotherChat = false);
	[[nodiscard]] rpl::producer<FullMsgId> showMessageRequested() const;
	[[nodiscard]] rpl::producer<FullMsgId> explicitNavigations() const;
	void setInsertTextCallback(Fn<void(QString)> callback);
	void insertTextAtCursor(const QString &text);
	void replyNextMessage(FullMsgId fullId, bool next = true);

	[[nodiscard]] Reactions::ButtonParameters reactionButtonParameters(
		not_null<const Element*> view,
		QPoint position,
		const TextState &reactionState) const;
	[[nodiscard]] ReplyButton::ButtonParameters replyButtonParameters(
		not_null<const Element*> view,
		QPoint position,
		const TextState &replyState) const;
	void toggleFavoriteReaction(not_null<Element*> view) const;


	[[nodiscard]] auto scrollKeyEvents() const
		-> rpl::producer<not_null<QKeyEvent*>>;

	// ElementDelegate interface.
	Context elementContext() override;
	bool elementUnderCursor(not_null<const Element*> view) override;
	SelectionModeResult elementInSelectionMode(const Element *view) override;
	QRect elementViewport(not_null<const Element*> view) override;
	bool elementIntersectsRange(
		not_null<const Element*> view,
		int from,
		int till) override;
	void elementStartStickerLoop(not_null<const Element*> view) override;
	void elementShowPollResults(
		not_null<PollData*> poll,
		FullMsgId context) override;
	void elementShowAddPollOption(
		not_null<Element*> view,
		not_null<PollData*> poll,
		FullMsgId context,
		QRect optionRect) override;
	void elementSubmitAddPollOption(FullMsgId context) override;
	void hideElementOverlay();
	void elementOpenPhoto(
		not_null<PhotoData*> photo,
		FullMsgId context) override;
	void elementOpenDocument(
		not_null<DocumentData*> document,
		FullMsgId context,
		bool showInMediaView = false) override;
	bool elementScrollToLocalY(
		not_null<const Element*> view,
		int localTop) override;
	void elementCancelUpload(const FullMsgId &context) override;
	void elementShowTooltip(
		const TextWithEntities &text,
		Fn<void()> hiddenCallback) override;
	void elementShowHiddenSenderTooltip(
		FullMsgId itemId,
		const TextWithEntities &text) override;
	Fn<bool(QRect)> elementEmojiRepaint(
		not_null<const Element*> view,
		const QPainter &p) const override;
	bool elementAnimationsPaused() override;
	bool elementHideReply(not_null<const Element*> view) override;
	bool elementShownUnread(not_null<const Element*> view) override;
	void elementSendBotCommand(
		const QString &command,
		const FullMsgId &context) override;
	void elementSearchInList(
		const QString &query,
		const FullMsgId &context) override;
	void elementHandleViaClick(not_null<UserData*> bot) override;
	ElementChatMode elementChatMode() override;
	bool elementBubblelessIncoming() override;
	not_null<Ui::PathShiftGradient*> elementPathShiftGradient() override;
	void elementReplyTo(const FullReplyTo &to) override;
	void elementStartInteraction(not_null<const Element*> view) override;
	void elementStartPremium(
		not_null<const Element*> view,
		Element *replacing) override;
	void elementCancelPremium(not_null<const Element*> view) override;
	void elementStartEffect(
		not_null<const Element*> view,
		Element *replacing) override;
	QString elementAuthorRank(not_null<const Element*> view) override;
	bool elementHideTopicButton(not_null<const Element*> view) override;
	GramReadLine *elementGramReadLine() override;
	Api::ReadMetricTag elementReadMetricTag(
		not_null<HistoryItem*> item) override;

	void collapseGapsUpdated();
	[[nodiscard]] auto collapseGaps() const
		-> const std::vector<Ui::CollapseGap> &;

	void setEmptyInfoWidget(base::unique_qptr<Ui::RpWidget> &&w);
	void setAboutView(AboutView *view);
	void aboutViewReplaced(const Element *was);
	void updateSize();
	void overrideChatMode(std::optional<ElementChatMode> mode);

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

	~ListWidget();

protected:
	void visibleTopBottomUpdated(
		int visibleTop,
		int visibleBottom) override;

	bool eventHook(QEvent *e) override; // calls touchEvent when necessary
	void touchEvent(QTouchEvent *e);
	void paintEvent(QPaintEvent *e) override;
	void focusInEvent(QFocusEvent *e) override;
	void keyPressEvent(QKeyEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *e) override;
	void mouseDoubleClickEvent(QMouseEvent *e) override;
	void enterEventHook(QEnterEvent *e) override;
	void leaveEventHook(QEvent *e) override;
	void contextMenuEvent(QContextMenuEvent *e) override;

	// Resize content and count natural widget height for the desired width.
	int resizeGetHeight(int newWidth) override;

private:
	friend class Tgw::ListScroll;
	friend class Tgw::ListSelection;
	friend class Tgw::ListTouch;

	[[nodiscard]] static int SelectionViewOffset(
		not_null<const ListWidget*> inner,
		not_null<const Element*> view);

	using ScrollTopState = ListMemento::ScrollTopState;
	using PointState = HistoryView::PointState;
	using CursorState = HistoryView::CursorState;
	using ChosenReaction = HistoryView::Reactions::ChosenReaction;
	using VideoUserpic = Dialogs::Ui::VideoUserpic;
	using ViewsMap = base::flat_map<
		not_null<HistoryItem*>,
		std::unique_ptr<Element>>;

	[[nodiscard]] const std::vector<Element*> &accessibleElements() const;
	void invalidateAccessibleElements();
	[[nodiscard]] int accessibilityNewestIndex(int count) const;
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
	void pruneAccessibilityIdentities();
	[[nodiscard]] auto computeActiveColumns(int row) const
		-> const std::vector<HistoryView::MessageSubItem> &;
	[[nodiscard]] auto accessibilitySubItemAt(int row, int column) const
		-> std::optional<HistoryView::MessageSubItem>;

	struct MouseState {
		MouseState();
		MouseState(
			FullMsgId itemId,
			int height,
			QPoint point,
			PointState pointState);

		FullMsgId itemId;
		int height = 0;
		QPoint point;
		PointState pointState;

		inline bool operator==(const MouseState &other) const {
			return (itemId == other.itemId)
				&& (point == other.point);
		}
		inline bool operator!=(const MouseState &other) const {
			return !(*this == other);
		}
	};
	struct KeptPosition {
		FullMsgId itemId;
		int shift = 0;
		std::optional<int> handoffY;
		bool bottom = false;
		bool holding = false;
		bool painted = false;
	};
	enum class Direction {
		Up,
		Down,
	};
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
	enum class DragSelectAction {
		None,
		Selecting,
		Deselecting,
	};

	void onTouchSelect();
	void onTouchScrollTimer();
	void markReadMetricsStale();
	void registerReadMetricsActivity();

	struct FirstContentHold;
	void applyViewerSlice(Data::MessagesSlice &&slice);
	void checkFirstContentHold(not_null<FirstContentHold*> hold);
	void scheduleFirstContentRelease(not_null<FirstContentHold*> hold);

	void updateAroundPositionFromNearest(int nearestIndex);
	void refreshRows(const Data::MessagesSlice &old);
	ScrollTopState countScrollState() const;
	void rememberScrollAnchor();
	void saveScrollState();
	void restoreScrollState();
	void applyScrollTopState();

	[[nodiscard]] bool jumpToBottomInsteadOfUnread() const;
	void showAroundPosition(
		Data::MessagePosition position,
		Fn<bool()> overrideInitialScroll);
	bool showAtPositionNow(
		Data::MessagePosition position,
		const Window::SectionShow &params,
		Fn<void(bool found)> done);
	bool showAtPositionKeptNow(
		Data::MessagePosition position,
		const Window::SectionShow &params,
		int roomAbove,
		Fn<void(bool found)> done);
	[[nodiscard]] Element *keptView() const;
	[[nodiscard]] int keptTop(not_null<const Element*> view) const;
	[[nodiscard]] bool keptHandoff() const;
	[[nodiscard]] int keptRoom() const;
	[[nodiscard]] std::optional<int> keptScrollTop() const;
	bool applyKeptPosition();
	void clearKeptPosition();
	void markKeptPainted();

	Ui::ChatPaintContext preparePaintContext(const QRect &clip) const;

	Element *viewForItem(FullMsgId itemId) const;
	Element *viewForItem(const HistoryItem *item) const;
	not_null<Element*> enforceViewForItem(
		not_null<HistoryItem*> item,
		ViewsMap &old);

	void mouseActionStart(
		const QPoint &globalPosition,
		Qt::MouseButton button,
		bool fromTouch = false);
	void mouseActionUpdate(const QPoint &globalPosition);
	void mouseActionUpdate();
	void mouseActionFinish(
		const QPoint &globalPosition,
		Qt::MouseButton button);
	void mouseActionCancel();
	std::unique_ptr<QMimeData> prepareDrag();
	void performDrag();
	style::cursor computeMouseCursor() const;
	int itemTop(not_null<const Element*> view) const;
	void repaintItem(FullMsgId itemId);
	void repaintItem(const Element *view);
	void repaintItem(const Element *view, QRect rect);
	void resizeItem(not_null<Element*> view);
	void refreshItem(not_null<const Element*> view);
	void viewHeightAdjusted(not_null<Element*> view);
	void showItemHighlight(not_null<HistoryItem*> item);
	void itemRemoved(not_null<const HistoryItem*> item);
	QPoint mapPointToItem(QPoint point, const Element *view) const;

	struct PlainRun {
		int64 startMinute = 0;
		int64 lastMinute = 0;
		bool mayMove = false;
	};
	struct RowTextState {
		std::optional<Element*> view;
		std::optional<StateRequest> request;
		TextState state;
	};
	struct HighlightedMenuTarget {
		not_null<Element*> view;
		QRect bounds;
	};

	void setupHighlightedMenuShortcut();
	void showHighlightedMenu(not_null<Element*> view);
	void showContextMenu(
		QContextMenuEvent *e,
		bool showFromTouch = false,
		std::optional<HighlightedMenuTarget> highlighted = std::nullopt);
	void reactionChosen(ChosenReaction reaction);

	void touchResetSpeed();
	void touchUpdateSpeed();
	void touchDeaccelerate(int32 elapsed);

	[[nodiscard]] int findItemIndexByY(int y) const;
	[[nodiscard]] not_null<Element*> findItemByY(int y) const;
	[[nodiscard]] Element *strictFindItemByY(int y) const;
	[[nodiscard]] int findNearestItem(Data::MessagePosition position) const;
	void viewReplaced(not_null<const Element*> was, Element *now);

	void checkMoveToOtherViewer();
	void updateVisibleTopItem();
	void updateItemsGeometry();
	[[nodiscard]] int refreshFirstShown();
	void applyBubblelessIncoming();
	[[nodiscard]] int collapseGapsTotal() const;
	[[nodiscard]] AboutView *aboutView() const;
	[[nodiscard]] int countBottomPadding() const;
	[[nodiscard]] int countItemsTop() const;
	void setItemsTop(int top);
	void refreshAttachmentsFromTill(int from, int till);
	void refreshAttachmentsAtIndex(int index);
	[[nodiscard]] int refreshPlainRunStart(int index);
	[[nodiscard]] PlainRun startPlainRun(not_null<const Element*> view) const;
	[[nodiscard]] bool continuePlainRun(
		PlainRun &run,
		not_null<const Element*> previous,
		not_null<const Element*> next,
		bool attached) const;
	[[nodiscard]] StateRequest rowTextStateRequest() const;
	[[nodiscard]] RowTextState stateUnderReactionButton(
		QPoint point,
		not_null<Reactions::ButtonParameters*> parameters) const;

	void toggleScrollDateShown();
	void repaintScrollDateCallback();
	bool displayScrollDate() const;
	void scrollDateHide();
	void scrollDateCheck();
	void scrollDateHideByTimer();
	void keepScrollDateForNow();
	void scrollDateCheckDownward();

	void computeScrollTo(
		int to,
		Data::MessagePosition position,
		anim::type animated,
		Fn<std::optional<int>()> placement = nullptr,
		crl::time duration = 0);
	enum class AnimatedScroll {
		Full,
		Part,
		None,
	};
	void scrollTo(
		int scrollTop,
		Data::MessagePosition attachPosition,
		int delta,
		AnimatedScroll type,
		Fn<std::optional<int>()> placement = nullptr,
		crl::time duration = 0);

	void trySwitchToWordSelection();
	void switchToWordSelection();
	void validateTrippleClickStartTime();
	SelectedItems collectSelectedItems() const;
	MessageIdsList collectSelectedIds() const;
	void pushSelectedItems();
	void removeItemSelection(
		const SelectedMap::const_iterator &i);
	bool hasSelectedText() const;
	bool hasSelectedItems() const;
	[[nodiscard]] HistorySelectedTextParts getSelectedTextParts() const;
	SelectionModeResult inSelectionMode() const;
	bool overSelectedItems() const;
	void setTextSelection(
		not_null<Element*> view,
		MessageSelection selection);
	int itemMinimalHeight() const;

	bool isGoodForSelection(
		SelectedMap &applyTo,
		not_null<HistoryItem*> item,
		int &totalCount) const;
	bool addToSelection(
		SelectedMap &applyTo,
		not_null<HistoryItem*> item) const;
	bool removeFromSelection(
		SelectedMap &applyTo,
		FullMsgId itemId) const;
	void changeSelection(
		SelectedMap &applyTo,
		not_null<HistoryItem*> item,
		SelectAction action) const;
	bool isSelectedGroup(
		const SelectedMap &applyTo,
		not_null<const Data::Group*> group) const;
	bool isSelectedAsGroup(
		const SelectedMap &applyTo,
		not_null<HistoryItem*> item) const;
	void changeSelectionAsGroup(
		SelectedMap &applyTo,
		not_null<HistoryItem*> item,
		SelectAction action) const;
	void changeAccessibilitySelection(int index, SelectAction action);
	void extendAccessibilitySelection(int oldIndex, int newIndex);
	[[nodiscard]] std::vector<not_null<HistoryItem*>> selectionUpTo(
		not_null<HistoryItem*> item) const;
	[[nodiscard]] std::vector<not_null<HistoryItem*>> collectBetween(
		not_null<HistoryItem*> from,
		not_null<HistoryItem*> to,
		int max) const;

	SelectedMap::iterator itemUnderPressSelection();
	SelectedMap::const_iterator itemUnderPressSelection() const;
	bool isItemUnderPressSelected() const;
	bool isInsideSelection(
		not_null<const Element*> view,
		not_null<HistoryItem*> exactItem,
		const MouseState &state) const;
	bool requiredToStartDragging(not_null<Element*> view) const;
	bool isPressInSelectedText(
		not_null<const Element*> view,
		TextState state) const;
	void updateDragSelection();
	void updateDragSelection(
		const Element *fromView,
		const MouseState &fromState,
		const Element *tillView,
		const MouseState &tillState);
	void updateDragSelection(
		std::vector<not_null<Element*>>::const_iterator from,
		std::vector<not_null<Element*>>::const_iterator till);
	void ensureDragSelectAction(
		std::vector<not_null<Element*>>::const_iterator from,
		std::vector<not_null<Element*>>::const_iterator till);
	void clearDragSelection();
	void applyDragSelection();
	void applyDragSelection(SelectedMap &applyTo) const;
	struct RenderSelectionState {
		TextSelection selection;
		bool fullMessageSelected = false;
		const MessageSelection *messageSelection = nullptr;
	};
	[[nodiscard]] RenderSelectionState itemRenderSelection(
		not_null<const Element*> view) const;
	[[nodiscard]] RenderSelectionState computeRenderSelection(
		not_null<const SelectedMap*> selected,
		not_null<const Element*> view) const;
	void applyUpdatedScrollState();
	void scrollToAnimationCallback(FullMsgId attachToId, int relativeTo);
	[[nodiscard]] bool scrollingToBottom() const;
	void startItemRevealAnimations();
	void revealItemsCallback();
	[[nodiscard]] bool keepsBottomForSending() const;
	void extendSendingLanding(crl::time duration);
	void checkSendingLanding();
	void cancelSendingLanding();
	void landInsertedSending();
	void scrollToBottomForSending();
	void keepRoomAtTheEnd(int idsLimit);
	void maybeMarkReactionsRead(not_null<HistoryItem*> item);

	std::optional<Ui::MessageSendingReveal> startMessageSendingAnimation(
		not_null<HistoryItem*> item,
		bool textFlightOnly = false);
	void showPremiumStickerTooltip(
		not_null<const HistoryView::Element*> view);

	void paintUserpics(
		QPainter &p,
		const Ui::ChatPaintContext &context,
		QRect clip);
	VideoUserpic *validateVideoUserpic(not_null<PeerData*> peer);
	void paintDates(
		QPainter &p,
		const Ui::ChatPaintContext &context,
		QRect clip);
	void paintForumThreadBars(
		QPainter &p,
		const Ui::ChatPaintContext &context,
		QRect clip);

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
	// Method has "bool (*Method)(not_null<Element*> view, QRect geometry)" signature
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

	// This function finds all forum thread bar elements that are displayed and calls template method
	// for each found date element (from the bottom to the top) using enumerateItems() method.
	//
	// Method has "bool (*Method)(not_null<Element*> view, int itemtop, int barTop)" signature
	// if it returns false the enumeration stops immediately.
	template <typename Method>
	void enumerateForumThreadBars(Method method);

	static constexpr auto kMinimalIdsLimit = 24;

	const not_null<ListDelegate*> _delegate;
	const not_null<Main::Session*> _session;
	const std::unique_ptr<EmojiInteractions> _emojiInteractions;
	const Context _context;
	const bool _inverted = false;

	Data::MessagePosition _aroundPosition;
	Data::MessagePosition _shownAtPosition;
	Data::MessagePosition _initialAroundPosition;
	int _aroundIndex = -1;
	int _idsLimit = kMinimalIdsLimit;
	Data::MessagesSlice _slice;
	bool _itemsKnownTillEnd = false;

	std::vector<not_null<Element*>> _items;
	ViewsMap _views, _viewsCapacity;
	int _itemsTop = 0;
	int _itemsWidth = 0;
	int _itemsHeight = 0;
	int _itemAverageHeight = 0;
	base::flat_set<not_null<Element*>> _itemRevealPending;
	base::flat_map<
		not_null<Element*>,
		Ui::ItemRevealAnimation> _itemRevealAnimations;
	Ui::ItemRevealLift _itemRevealLift;
	struct SendingLanding {
		base::flat_set<not_null<const HistoryItem*>> pending;
		base::flat_set<not_null<const HistoryItem*>> landed;
		crl::time till = 0;
		bool active = false;
		bool reached = false;
	};
	SendingLanding _sendingLanding;
	base::Timer _sendingLandingTimer;
	int _itemsRevealHeight = 0;
	rpl::event_stream<> _itemsRevealHeightChanges;
	base::flat_set<not_null<const HistoryItem*>> _animatedStickersPlayed;
	base::flat_map<not_null<PeerData*>, Ui::PeerUserpicView> _userpics;
	base::flat_map<not_null<PeerData*>, Ui::PeerUserpicView> _userpicsCache;
	base::flat_map<MsgId, Ui::PeerUserpicView> _hiddenSenderUserpics;
	base::flat_map<
		not_null<PeerData*>,
		std::unique_ptr<VideoUserpic>> _videoUserpics;

	const std::unique_ptr<Ui::PathShiftGradient> _pathGradient;
	std::unique_ptr<GramReadLine> _gramReadLine;
	QPainterPath _highlightPathCache;

	base::unique_qptr<Ui::RpWidget> _emptyInfo = nullptr;
	AboutView *_aboutView = nullptr;
	std::unique_ptr<BotThreadButton> _botThreadButton;

	std::unique_ptr<HistoryView::Reactions::Manager> _reactionsManager;
	rpl::variable<HistoryItem*> _reactionsItem;
	bool _useCornerReply = false;
	bool _useCornerReaction = false;

	std::unique_ptr<ReplyButton::Manager> _replyButtonManager;

	std::unique_ptr<TranslateTracker> _translateTracker;
	std::unique_ptr<ReadMetricsTracker> _readMetricsTracker;
	bool _readMetricsStale = false;

	int _minHeight = 0;
	int _visibleTop = 0;
	int _visibleBottom = 0;
	Element *_visibleTopItem = nullptr;
	int _visibleTopFromItem = 0;
	ScrollTopState _scrollTopState;
	Tgw::ScrollFlight _scrollToFlight;
	Ui::Animations::Simple _scrollToAnimation;
	bool _scrollToBottomAnimation = false;
	Fn<bool()> _overrideInitialScroll;
	std::optional<KeptPosition> _kept;

	bool _scrollInited = false;
	bool _scrollDateShown = false;
	Ui::Animations::Simple _scrollDateOpacity;
	SingleQueuedInvokation _scrollDateCheck;
	base::Timer _scrollDateHideTimer;
	Element *_scrollDateLastItem = nullptr;
	int _scrollDateLastItemTop = 0;
	bool _scrollDateAfterDayCrossing = false;
	ClickHandlerPtr _scrollDateLink;
	int _forumThreadBarWidth = 0;
	Ui::PeerUserpicView _forumThreadBarUserpicView;
	ClickHandlerPtr _forumThreadBarLink;
	SingleQueuedInvokation _applyUpdatedScrollState;

	MessagesBar _bar;
	FullMsgId _barItemId;
	rpl::variable<QString> _barText;

	LinkPreview _linkPreview;
	MouseAction _mouseAction = MouseAction::None;
	TextSelectType _mouseSelectType = TextSelectType::Letters;
	QPoint _mousePosition;
	MouseState _overState;
	MouseState _pressState;
	Element *_overElement = nullptr;
	HistoryItem *_overItemExact = nullptr;
	HistoryItem *_pressItemExact = nullptr;
	CursorState _mouseCursorState = CursorState();
	TextState _mouseTextAnchor;
	bool _pressWasInactive = false;
	FullMsgId _overSenderUserpicItemId;
	bool _mouseActive = false;

	bool _selectEnabled = false;
	HistoryItem *_selectedTextItem = nullptr;
	MessageSelection _selectedTextSelection;
	TextForMimeData _selectedText;
	KeyboardTextSelection _keyboardTextSelection;
	SelectedMap _selected;
	base::flat_set<FullMsgId> _dragSelected;
	DragSelectAction _dragSelectAction = DragSelectAction::None;
	bool _dragSelectDirectionUp = false;
	// Was some text selected in current drag action.
	bool _wasSelectedText = false;
	std::optional<Data::ReportInput> _chooseForReportReason;
	Qt::CursorShape _cursor = style::cur_default;

	bool _isChatWide = false;
	bool _bubblelessIncoming = false;
	bool _refreshingViewer = false;
	bool _firstContentShown = false;
	bool _showFinished = false;
	bool _resizePending = false;
	bool _ownScroll = false;
	std::optional<ElementChatMode> _overrideChatMode;

	int _accessibilityFocusedIndex = -1;
	bool _announceFirstMessages = false;
	HistoryItem *_accessibilityFocusedItem = nullptr;
	HistoryItem *_accessibilitySelectionAnchor = nullptr;
	mutable base::flat_map<
		not_null<const HistoryItem*>,
		quintptr> _accessibilityIdentities;
	mutable quintptr _accessibilityIdentityCounter = 0;
	mutable std::optional<std::vector<Element*>> _accessibleElements;
	mutable const Element *_accessibilityUnreadBar = nullptr;
	mutable int _accessibilityUnreadBarIndex = -1;
	mutable const HistoryView::Element *_activeColumnsView = nullptr;
	mutable std::vector<HistoryView::MessageSubItem> _activeColumns;

	// _menu must be destroyed before _whoReactedMenuLifetime.
	rpl::lifetime _whoReactedMenuLifetime;
	base::unique_qptr<Ui::PopupMenu> _menu;

	QPoint _trippleClickPoint;
	crl::time _trippleClickStartTime = 0;

	ElementHighlighter _highlighter;

	mutable bool _lastInSelectionMode = false;
	mutable Ui::Animations::Simple _inSelectionModeAnimation;

	// scroll by touch support (at least Windows Surface tablets)
	bool _touchScroll = false;
	bool _touchSelect = false;
	bool _touchInProgress = false;
	bool _horizontalScrollLocked = false;
	QPoint _touchStart, _touchPrevPos, _touchPos;
	rpl::variable<bool> _touchMaybeSelecting;
	base::Timer _touchSelectTimer;
	std::unique_ptr<Tgw::WidgetTouch> _widgetTouch;
	std::unique_ptr<Tgw::WidgetSelection> _widgetSelection;

	Ui::DraggingScrollManager _selectScroll;

	InfoTooltip _topToast;
	AnchoredTooltip _hiddenSenderTooltip;

	Ui::TouchScrollState _touchScrollState = Ui::TouchScrollState();
	bool _touchPrevPosValid = false;
	bool _touchWaitingAcceleration = false;
	QPoint _touchSpeed;
	crl::time _touchSpeedTime = 0;
	crl::time _touchAccelerationTime = 0;
	crl::time _touchTime = 0;
	base::Timer _touchScrollTimer;
	TouchScroll _touchElastic;
	Ui::MiddleClickAutoscroll _middleClickAutoscroll;

	rpl::event_stream<FullMsgId> _requestedToEditMessage;
	rpl::event_stream<ReplyToMessageRequest> _requestedToReplyToMessage;
	rpl::event_stream<FullMsgId> _requestedToShowMessage;
	rpl::event_stream<FullMsgId> _explicitNavigations;
	Fn<void(QString)> _insertTextCallback;
	rpl::event_stream<not_null<QKeyEvent*>> _scrollKeyEvents;

	[[nodiscard]] ElementOverlayHost &ensureOverlayHost();
	std::unique_ptr<ElementOverlayHost> _overlayHost;

	void setupThanosEffect();
	std::unique_ptr<Ui::ThanosEffectController> _thanosController;

	crl::time _firstContentDeadline = 0;
	rpl::lifetime _viewerLifetime;

};

void ConfirmDeleteSelectedItems(not_null<ListWidget*> widget);
void ConfirmForwardSelectedItems(not_null<ListWidget*> widget);
void ConfirmSendNowSelectedItems(not_null<ListWidget*> widget);

[[nodiscard]] CopyRestrictionType CopyRestrictionTypeFor(
	not_null<PeerData*> peer,
	HistoryItem *item = nullptr);
[[nodiscard]] CopyRestrictionType CopyMediaRestrictionTypeFor(
	not_null<PeerData*> peer,
	not_null<HistoryItem*> item);
[[nodiscard]] CopyRestrictionType SelectRestrictionTypeFor(
	not_null<PeerData*> peer);

inline constexpr auto kFirstRevealTimeout = crl::time(300);

[[nodiscard]] PeerData *FirstRevealWaitPeer(not_null<HistoryItem*> item);

} // namespace HistoryView
