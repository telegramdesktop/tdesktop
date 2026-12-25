/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "history/view/history_view_bottom_info.h"
#include "history/view/history_view_element.h"
#include "iv/markdown/iv_markdown_article.h"
#include "ui/effects/animations.h"

class QPainter;
class HistoryItem;
struct HistoryMessageEdited;
struct HistoryMessageForwarded;
struct HistoryMessageReplyMarkup;
struct HistoryMessageSuggestion;
struct HistoryMessageReply;

namespace Data {
struct ReactionId;
} // namespace Data

namespace Ui {
struct BubbleRounding;
class RoundCheckbox;
struct TornEdgeCache;
} // namespace Ui

namespace HistoryView {

class ViewButton;
class WebPage;
class TranscribeButton;
class Message;

namespace Reactions {
class InlineList;
} // namespace Reactions

namespace ReplyButton {
struct ButtonParameters;
} // namespace ReplyButton

// Special type of Component for the channel actions log.
struct LogEntryOriginal : RuntimeComponent<LogEntryOriginal, Element> {
	LogEntryOriginal();
	LogEntryOriginal(LogEntryOriginal &&other);
	LogEntryOriginal &operator=(LogEntryOriginal &&other);
	~LogEntryOriginal();

	std::unique_ptr<WebPage> page;
};

struct Factcheck : RuntimeComponent<Factcheck, Element> {
	std::unique_ptr<WebPage> page;
	bool expanded = false;
};

struct PsaTooltipState : RuntimeComponent<PsaTooltipState, Element> {
	QString type;
	mutable ClickHandlerPtr link;
	mutable Ui::Animations::Simple buttonVisibleAnimation;
	mutable bool buttonVisible = true;
};

struct HiddenSenderTooltip
: RuntimeComponent<HiddenSenderTooltip, Element> {
	mutable QRect linkRect;
	mutable int cachedWidth = -1;
};

struct InstantViewMediaRuntime
: RuntimeComponent<InstantViewMediaRuntime, Element> {
	QString pageUrl;
	QSize forcedSize;
	Media *forcedFor = nullptr;
	double mediaPixelScale = 1.;
};

struct HistoryMessageRichPage
: RuntimeComponent<HistoryMessageRichPage, Element> {
	HistoryMessageRichPage();
	[[nodiscard]] QMargins edgeSkips() const;

	struct Host final : Iv::Markdown::MediaBlockHost {
		base::weak_ptr<Message> owner;

		void requestRepaint(QRect articleRect) override;
		void requestRelayout(QRect articleRect) override;
	};

	std::shared_ptr<const Iv::RichPage> page;
	std::shared_ptr<Iv::Markdown::MediaRuntime> mediaRuntime;

	// The article and its media blocks keep a raw MediaBlockHost pointer,
	// while components are moved on each composer mask change, so the
	// host must live on the heap to have a stable address.
	std::unique_ptr<Host> host;

	Iv::Markdown::MarkdownArticle article;
	Iv::Markdown::MarkdownArticleThinkingPaintCache thinkingPaintCache;
	std::unique_ptr<Ui::TornEdgeCache> tornEdges;
	rpl::lifetime highlightReadyLifetime;
	int paletteVersion = -1;
	TimeId registeredFormattedDateUpdate = 0;
	// Probing at the max width again would undo the final bubble layout.
	mutable int textualWidth = 0;
	mutable uint16 demandedTextWidth = 0;
	bool hasUnsupportedBlocks = false;
	mutable ClickHandlerPtr handler;
	mutable std::optional<Iv::Markdown::MarkdownArticleHorizontalScrollHit> handlerHorizontalScrollHit;
	mutable QPoint handlerHorizontalScrollPoint;
	mutable bool handlerHorizontalScrollActive = false;
	mutable ClickHandlerPtr handlerHorizontalScrollPressed;
	mutable int handlerCodeHeaderSegmentIndex = -1;
	mutable std::optional<Iv::Markdown::PreparedLink> handlerPreparedLink;
	mutable Iv::Markdown::MediaActivation handlerMediaActivation;
	mutable Iv::Markdown::PreparedPlaceholderBlockId handlerPlaceholderId;
	mutable QPoint handlerPlaceholderPoint;
	mutable Iv::Markdown::PreparedPlaceholderBlockId pressedPlaceholderId;
	mutable ClickHandlerPtr pressedPlaceholderHandler;
	mutable Iv::Markdown::MarkdownArticleButtonRowHit handlerButtonRow;
	mutable ClickHandlerPtr handlerButtonRowHandler;
	mutable Iv::Markdown::MarkdownArticleButtonRowHit pressedButtonRow;
	mutable ClickHandlerPtr pressedButtonRowHandler;
	mutable std::optional<Iv::Markdown::PreparedEditListItemSource>
		handlerTaskItem;
	mutable std::optional<QPoint> handlerInlineButtonPoint;
	mutable ClickHandlerPtr handlerInlineButtonHandler;
	mutable ClickHandlerPtr pressedInlineButtonHandler;
};

enum class BadgeRole : uchar {
	User,
	Admin,
	Creator,
};

struct RightBadge : RuntimeComponent<RightBadge, Element> {
	Ui::Text::String tag;
	Ui::Text::String boosts;
	mutable ClickHandlerPtr tagLink;
	mutable ClickHandlerPtr boostsLink;
	int width = 0;
	BadgeRole role = BadgeRole::User;
	bool overridden = false;
	bool special = false;
	mutable std::unique_ptr<Ui::RippleAnimation> ripple;
	mutable QPoint lastPoint;
};

struct TextAppearing : RuntimeComponent<TextAppearing, Element> {
	std::vector<Ui::Text::LineLayoutInfo> lines;
	int textWidth = 0;
	int shownLine = 0;
	int revealedLineWidth = 0;
	int startLineWidth = 0;
	int targetLineWidth = 0;
	int shownWidth = 0;
	int shownHeight = 0;
	int targetHeight = 0;
	crl::time widthDuration = 0;
	Ui::Animations::Simple widthAnimation;
	Ui::Animations::Simple heightAnimation;
	bool geometryValid = false;
	bool finishOnRecount = false;
	bool startedForText = false;
	bool finalizing = false;
	bool use = false;
	mutable QImage lineCache;
	mutable QImage gradientMask;
};

struct BottomRippleMask {
	QImage image;
	int shift = 0;
};

extern const char kOptionUnlimitedMessageWidth[];

class Message final : public Element {
public:
	Message(
		not_null<ElementDelegate*> delegate,
		not_null<HistoryItem*> data,
		Element *replacing);
	~Message();

	[[nodiscard]] Ui::BubbleRounding countBubbleRounding() const;

	void clickHandlerPressedChanged(
		const ClickHandlerPtr &handler,
		bool pressed) override;

	[[nodiscard]] const HistoryMessageEdited *displayedEditBadge() const;
	[[nodiscard]] HistoryMessageEdited *displayedEditBadge();

	bool embedReactionsInBubble() const override;

	int marginTop() const override;
	int marginBottom() const override;
	void draw(QPainter &p, PaintContext context) const override;
	PointState pointState(QPoint point) const override;
	TextState textState(
		QPoint point,
		StateRequest request) const override;
	void updatePressed(QPoint point) override;
	bool consumeHorizontalScroll(
		QPoint position,
		int delta,
		Qt::ScrollPhase phase) override;
	[[nodiscard]] bool canConsumeHorizontalScroll(
		QPoint position,
		int delta) const override;
	void drawInfo(
		QPainter &p,
		const PaintContext &context,
		int right,
		int bottom,
		int width,
		InfoDisplayType type) const override;
	TextState bottomInfoTextState(
		int right,
		int bottom,
		QPoint point,
		InfoDisplayType type) const override;
	MessageSelection selectionFromStates(
		const TextState &anchor,
		const TextState &current,
		TextSelectType type) const override;
	TextForMimeData selectedText(TextSelection selection) const override;
	TextForMimeData selectedText(
		const MessageSelection &selection) const override;
	SelectedQuote selectedQuote(TextSelection selection) const override;
	SelectedQuote selectedQuote(
		const MessageSelection &selection) const override;
	TextSelection selectionFromQuote(
		const SelectedQuote &quote) const override;
	HighlightYRange richQuoteHighlightYRange(
		const Ui::ChatPaintRichQuote &quote) const override;
	TextSelection adjustSelection(
		TextSelection selection,
		TextSelectType type) const override;
	MessageSelection adjustSelection(
		const MessageSelection &selection,
		TextSelectType type) const override;
	TextSelection selectionForEdit(
		const MessageSelection &selection) const override;
	bool selectionContains(
		const MessageSelection &selection,
		const TextState &state) const override;

	Reactions::ButtonParameters reactionButtonParameters(
		QPoint position,
		const TextState &reactionState) const override;
	ReplyButton::ButtonParameters replyButtonParameters(
		QPoint position,
		const TextState &replyState) const override;
	int reactionsOptimalWidth() const override;

	void unloadHeavyPart() override;
	void unloadTextLayout() override;
	bool hasTextLayout() const override;

	// hasFromPhoto() returns true even if we don't display the photo
	// but we need to skip a place at the left side for this photo
	bool hasFromPhoto() const override;
	bool displayFromPhoto() const override;
	bool hasFromName() const override;
	bool displayFromName() const override;
	bool displayForwardedFrom() const override;
	bool hasOutLayout() const override;
	bool hasPlainReply() const override;
	bool drawBubble() const override;
	bool hasBubble() const override;
	TopicButton *displayedTopicButton() const override;
	bool unwrapped() const override;
	int minWidthForMedia() const override;
	bool displayRightActionComments() const;
	std::optional<QSize> rightActionSize() const override;
	void drawRightAction(
		QPainter &p,
		const PaintContext &context,
		int left,
		int top,
		int outerWidth) const override;
	[[nodiscard]] ClickHandlerPtr rightActionLink(
		std::optional<QPoint> pressPoint) const override;
	[[nodiscard]] TimeId displayedEditDate() const override;
	[[nodiscard]] bool toggleSelectionByHandlerClick(
		const ClickHandlerPtr &handler) const override;
	[[nodiscard]] bool allowTextSelectionByHandler(
		const ClickHandlerPtr &handler,
		bool fromTouch) const override;
	[[nodiscard]] int infoWidth() const override;
	[[nodiscard]] int bottomInfoFirstLineWidth() const override;
	[[nodiscard]] bool bottomInfoIsWide() const override;
	[[nodiscard]] bool isSignedAuthorElided() const override;

	void itemDataChanged() override;
	void refreshBubbleless() override;

	void applyGroupAdminChanges(
		const base::flat_set<UserId> &changes) override;

	void animateReaction(Ui::ReactionFlyAnimationArgs &&args) override;

	auto takeEffectAnimation()
	-> std::unique_ptr<Ui::ReactionFlyAnimation> override;

	QRect effectIconGeometry() const override;
	QRect innerGeometry() const override;
	QPoint mediaTopLeft() const override;
	[[nodiscard]] BottomRippleMask bottomRippleMask(int buttonHeight) const;

	void setInstantViewMediaRuntime(QString pageUrl);
	[[nodiscard]] bool hasRichPage() const;
	void requestRichPageRepaint(QRect articleRect) const;
	void requestRichPageRelayout(QRect articleRect);

private:
	struct CommentsButton;
	struct LinkRipple;
	struct FromNameStatus;
	struct NameLineLayout;
	struct RightAction;

	void refreshDataIdHook() override;
	bool hasHeavyPart() const override;

	bool updateBottomInfo();

	void initPaidInformation();
	void refreshSuggestedInfo(
		not_null<HistoryItem*> item,
		not_null<const HistoryMessageSuggestion*> suggest,
		const HistoryMessageReply *reply);
	void initLogEntryOriginal();
	void initPsa();
	void fromNameUpdated(int width) const;

	[[nodiscard]] TextSelection skipTextSelection(
		TextSelection selection) const;
	[[nodiscard]] TextSelection unskipTextSelection(
		TextSelection selection) const;

	void toggleCommentsButtonRipple(bool pressed);
	void createCommentsButtonRipple();

	void toggleTopicButtonRipple(bool pressed);
	void createTopicButtonRipple();

	void toggleLinkRipple(bool pressed);
	void recordLinkRipplePoint(
		QPoint point,
		QPoint textOrigin) const;
	void paintLinkRipple(
		QPainter &p,
		const ClickHandlerPtr &handler,
		QRect linkRect,
		QPoint textPosition) const;
	void createLinkRippleMask(
		const QPainterPath &path,
		QPoint textPosition,
		int useWidth,
		style::margins padding,
		int radius) const;
	void createLinkRippleMask(
		QRect linkRect,
		QPoint textPosition,
		style::margins padding,
		int radius) const;

	void toggleRightActionRipple(bool pressed);
	void toggleBadgeRipple(bool pressed);

	void toggleReplyRipple(bool pressed);
	void toggleSummaryHeaderRipple(bool pressed);

	void paintCommentsButton(
		QPainter &p,
		QRect &g,
		const PaintContext &context) const;
	void paintFromName(
		QPainter &p,
		QRect &trect,
		const PaintContext &context) const;
	void paintFromNameVerification(
		QPainter &p,
		DocumentId iconId,
		QPoint position,
		QColor color,
		crl::time now) const;
	void paintFromNameStatus(
		QPainter &p,
		const PaintContext &context,
		PeerData *from,
		QPoint position,
		QColor nameFg) const;
	void paintNameLine(QPainter &p, const PaintContext &context) const;
	void paintEphemeralBadge(
		QPainter &p,
		QRect &trect,
		const PaintContext &context) const;
	void paintTopicButton(
		QPainter &p,
		QRect &trect,
		const PaintContext &context) const;
	void paintForwardedInfo(
		QPainter &p,
		QRect &trect,
		const PaintContext &context) const;
	void paintReplyInfo(
		QPainter &p,
		QRect &trect,
		const PaintContext &context) const;
	void paintSummaryHeaderInfo(
		QPainter &p,
		QRect &trect,
		const PaintContext &context) const;
	// This method draws "via @bot" if it is not painted
	// in forwarded info or in from name.
	void paintViaBotIdInfo(
		QPainter &p,
		QRect &trect,
		const PaintContext &context) const;
	void paintText(
		QPainter &p,
		QRect &trect,
		const PaintContext &context) const;
	void paintRichText(
		QPainter &p,
		not_null<HistoryMessageRichPage*> rich,
		QRect rect,
		const PaintContext &context) const;

	bool getStateCommentsButton(
		QPoint point,
		QRect &g,
		not_null<TextState*> outResult) const;
	bool getStateFromName(
		QPoint point,
		QRect &trect,
		not_null<TextState*> outResult) const;
	bool getStateFromNameStatus(
		int x,
		int statusLeft,
		not_null<PeerData*> from,
		not_null<TextState*> outResult) const;
	bool getStateNameLine(
		QPoint point,
		not_null<TextState*> outResult) const;
	bool getStateTopicButton(
		QPoint point,
		QRect &trect,
		not_null<TextState*> outResult) const;
	bool getStateForwardedInfo(
		QPoint point,
		QRect &trect,
		not_null<TextState*> outResult,
		StateRequest request) const;
	bool getStateReplyInfo(
		QPoint point,
		QRect &trect,
		not_null<TextState*> outResult) const;
	bool getStateSummaryHeaderInfo(
		QPoint point,
		QRect &trect,
		not_null<TextState*> outResult) const;
	bool getStateViaBotIdInfo(
		QPoint point,
		QRect &trect,
		not_null<TextState*> outResult) const;
	bool getStateText(
		QPoint point,
		QRect &trect,
		not_null<TextState*> outResult,
		StateRequest request) const;

	void updateMediaInBubbleState();
	void updateRichPageInBubbleState();
	[[nodiscard]] auto countRichPageBubbleEdges() const
	-> Iv::Markdown::MarkdownArticleBubbleEdges;
	[[nodiscard]] bool richPageInfoRow() const;
	QRect countGeometry() const override;
	[[nodiscard]] int bubblelessSkipTop() const;
	[[nodiscard]] int bubblelessSkipBottom() const;
	[[nodiscard]] QRect bubblelessRowRect() const;
	[[nodiscard]] QRect bubblelessContentRect() const;
	[[nodiscard]] QRect servicePreMessageRect(QRect content) const;
	[[nodiscard]] int plainHeaderHeight() const;
	[[nodiscard]] QRect plainHeaderGeometry() const;
	[[nodiscard]] int plainInfoMaxWidth(int width) const;
	[[nodiscard]] int roundActionSize() const;
	[[nodiscard]] int plainActionTop(QRect content, int height) const;
	[[nodiscard]] int plainReplyCenter() const;
	void fitPlainSelectionCheck(QPainter &p, QRect check) const;
	[[nodiscard]] NameLineLayout nameLineLayout() const;
	[[nodiscard]] QRect plainEffectIconGeometry() const;
	void refreshPlainLines();
	void layoutPlainLines(int newWidth, int contentWidth);
	void paintPlainLines(QPainter &p, const PaintContext &context) const;
	[[nodiscard]] bool getStatePlainLines(
		QPoint point,
		StateRequest request,
		not_null<TextState*> outResult) const;
	[[nodiscard]] bool hasSummarizeButton() const;
	[[nodiscard]] int bubblelessColumnLeft() const;
	[[nodiscard]] int bubblelessColumnWidth(int width) const;
	[[nodiscard]] int bubblelessKeyboardWidth(int contentWidth) const;
	[[nodiscard]] QRect mediaEffectRect(QRect bubble) const;
	int layoutInlineKeyboard(
		not_null<ReplyKeyboard*> keyboard,
		int contentWidth) const;
	[[nodiscard]] QRect viewButtonRect(QRect area) const;
	[[nodiscard]] int bubblelessHeaderWidth(
		int available,
		int maxWidth) const;
	[[nodiscard]] bool mediaEndsContent() const;
	[[nodiscard]] int reactionsSkip() const;
	[[nodiscard]] int keyboardSkip() const;
	[[nodiscard]] int plainFooterHeight() const;
	[[nodiscard]] QRect plainCommentsGeometry() const;
	[[nodiscard]] bool computeBubbleless() const;
	void resizeBubblelessMedia(int contentWidth);
	[[nodiscard]] Ui::BubbleRounding countMessageRounding() const;
	[[nodiscard]] Ui::BubbleRounding bubblelessRounding() const;
	[[nodiscard]] Ui::BubbleRounding countKeyboardRounding() const;
	[[nodiscard]] Ui::BubbleRounding countBubbleRounding(
		Ui::BubbleRounding messageRounding) const;

	int resizeContentGetHeight(int newWidth);
	QSize performCountOptimalSize() override;
	QSize performCountCurrentSize(int newWidth) override;
	bool hasVisibleText() const override;
	[[nodiscard]] int visibleTextLength() const;
	[[nodiscard]] int visibleMediaTextLength() const;
	[[nodiscard]] int bottomInfoHeight() const;
	[[nodiscard]] bool usesMessageInfoLayout() const;
	[[nodiscard]] bool needInfoDisplay() const;
	[[nodiscard]] bool invertMedia() const;
	[[nodiscard]] bool hasFastReply() const;
	[[nodiscard]] bool displayFastReply() const;

	[[nodiscard]] bool isPinnedContext() const;
	[[nodiscard]] bool isCommentsRootView() const;

	[[nodiscard]] bool displayFastShare() const;
	[[nodiscard]] bool displayGoToOriginal() const;
	[[nodiscard]] ClickHandlerPtr fastReplyLink() const;
	[[nodiscard]] ClickHandlerPtr prepareRightActionLink() const;

	void ensureRightAction() const;
	void refreshTopicButton();
	void refreshInfoSkipBlock(HistoryItem *textItem);
	[[nodiscard]] int monospaceMaxWidth() const;
	[[nodiscard]] int bubbleTextWidth(int bubbleWidth) const;
	[[nodiscard]] int richPageDemandedTextWidth() const;
	[[nodiscard]] int bubbleTextualWidth() const;

	void ensureSummarizeButton() const;
	void paintSummarize(
		QPainter &p,
		int x,
		int y,
		bool right,
		const PaintContext &context,
		QRect g) const;

	void updateViewButtonExistence();
	[[nodiscard]] int viewButtonHeight() const;
	[[nodiscard]] bool prepareRichPageTextRect(QRect &trect) const;
	[[nodiscard]] QRect richPageRect(QRect trect) const;
	[[nodiscard]] QPoint prepareRichPageStateRect(
		QPoint point,
		QRect &trect) const;
	void activateRichPagePreparedLink(
		const Iv::Markdown::PreparedLink &link,
		ClickContext context) const;
	void activateRichPageMedia(
		const Iv::Markdown::MediaActivation &activation,
		ClickContext context) const;

	[[nodiscard]] WebPage *logEntryOriginal() const;
	[[nodiscard]] WebPage *factcheckBlock() const;

	[[nodiscard]] ClickHandlerPtr createGoToCommentsLink() const;
	[[nodiscard]] ClickHandlerPtr psaTooltipLink() const;
	void psaTooltipToggled(bool shown) const;
	void invalidateTextDependentCache() override;

	bool textAppearValidate();
	bool textAppearCheckLine();
	void textAppearStartWidthAnimation(not_null<TextAppearing*> appearing);
	void textAppearStartHeightAnimation(
		not_null<TextAppearing*> appearing,
		int targetHeight);
	void textAppearWidthCallback();
	void textAppearHeightCallback();
	[[nodiscard]] int textAppearTargetHeight(
		not_null<TextAppearing*> appearing) const;

	void refreshRightBadge();
	[[nodiscard]] int fromNameMaxWidth() const;
	[[nodiscard]] int rightBadgeWidth() const;
	void validateFromNameText(PeerData *from) const;
	void ensureFromNameStatusLink(not_null<PeerData*> peer) const;
	[[nodiscard]] ClickHandlerPtr badgeTagLink(
		not_null<const RightBadge*> badge) const;
	[[nodiscard]] ClickHandlerPtr badgeBoostsLink(
		not_null<const RightBadge*> badge) const;
	[[nodiscard]] EmojiStatusId fromNameStatusId(
		not_null<PeerData*> from) const;

	mutable std::unique_ptr<RightAction> _rightAction;
	mutable ClickHandlerPtr _fastReplyLink;
	mutable std::unique_ptr<ViewButton> _viewButton;
	std::unique_ptr<TopicButton> _topicButton;
	mutable std::unique_ptr<LinkRipple> _linkRipple;
	mutable QPoint _linkRippleLastPoint;
	mutable std::unique_ptr<CommentsButton> _comments;
	mutable std::unique_ptr<Ui::Text::LayoutCache> _textLayoutCache;
	mutable std::unique_ptr<TranscribeButton> _summarize;

	mutable Ui::Text::String _fromName;
	mutable std::unique_ptr<Ui::Text::CustomEmoji> _fromNameVerification;
	mutable std::unique_ptr<FromNameStatus> _fromNameStatus;
	mutable std::unique_ptr<Ui::RoundCheckbox> _selectionRoundCheckbox;
	mutable uint32 _fromNameVersion : 16 = 0;
	uint32 _nonTextMaxWidth : 16 = 0;
	mutable int _bubbleTextualWidthMinimum : 16 = -1;
	mutable int _bubbleTextualWidthCache : 16 = 0;
	uint32 _bubbleWidthLimit : 26 = 0;
	uint32 _invertMedia : 1 = 0;
	uint32 _hideReply : 1 = 0;
	uint32 _postShowingAuthor : 1 = 0;
	mutable uint32 _fromLinkRipplePointSet : 1 = 0;
	mutable uint32 _selectionCheckGray : 1 = 0;

	BottomInfo _bottomInfo;
	mutable QPoint _lastMediaPosition;

};

} // namespace HistoryView
