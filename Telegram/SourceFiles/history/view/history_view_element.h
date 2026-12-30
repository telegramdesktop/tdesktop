/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/flags.h"
#include "base/runtime_composer.h"
#include "base/weak_ptr.h"
#include "history/view/history_view_object.h"
#include "ui/userpic_view.h"

class QPainter;
class History;
class HistoryBlock;
class HistoryItem;
class UserData;
struct HistoryMessageReply;
struct HistoryMessageForwarded;
struct PreparedServiceText;
struct HistoryMessageReplyMarkup;
class ReplyKeyboard;

namespace Api {
struct ReadMetricTag;
} // namespace Api

namespace Data {
class Thread;
struct Reaction;
struct ReactionId;
} // namespace Data

namespace Iv {
struct BuiltRichQuote;
struct RichPageBlocksSlice;
} // namespace Iv

namespace Window {
class SessionController;
} // namespace Window

namespace Ui {
class PathShiftGradient;
struct BubblePattern;
struct ChatPaintContext;
struct ChatPaintHighlight;
struct ChatPaintRichQuote;
class ChatStyle;
struct ReactionFlyAnimationArgs;
class ReactionFlyAnimation;
class RippleAnimation;
struct ColorCollectible;
} // namespace Ui

namespace HistoryView::Reactions {
struct ButtonParameters;
class InlineList;
} // namespace HistoryView::Reactions

namespace HistoryView::ReplyButton {
struct ButtonParameters;
} // namespace HistoryView::ReplyButton

namespace HistoryView {

using PaintContext = Ui::ChatPaintContext;
enum class BadgeRole : uchar;
enum class PointState : char;
enum class InfoDisplayType : char;
struct StateRequest;
struct TextState;
struct MessageSelection;
class GramReadLine;
class Media;
class Reply;
struct HistoryMessageRichPage;
struct HighlightYRange;

enum class Context : char {
	History,
	Replies,
	Pinned,
	AdminLog,
	ContactPreview,
	Monoforum,
	SavedSublist,
	TTLViewer,
	ShortcutMessages,
	ScheduledTopic,
	ChatPreview,
	WelcomeMessages,
	MediaEditor,
};

enum class OnlyEmojiAndSpaces : char {
	Unknown,
	Yes,
	No,
};

struct SelectionModeResult {
	bool inSelectionMode = false;
	float64 progress = 0.0;
};

enum class ElementChatMode : char {
	Default,
	Wide,
	Narrow, // monoforum with left tabs
};

class Element;
class ElementDelegate {
public:
	virtual Context elementContext() = 0;
	[[nodiscard]] virtual bool elementIsDetached() const {
		return false;
	}
	virtual bool elementUnderCursor(not_null<const Element*> view) = 0;
	virtual SelectionModeResult elementInSelectionMode(
		const Element *view) = 0;
	virtual bool elementIntersectsRange(
		not_null<const Element*> view,
		int from,
		int till) = 0;
	virtual void elementStartStickerLoop(not_null<const Element*> view) = 0;
	virtual void elementShowPollResults(
		not_null<PollData*> poll,
		FullMsgId context) = 0;
	virtual void elementShowAddPollOption(
		not_null<Element*> view,
		not_null<PollData*> poll,
		FullMsgId context,
		QRect optionRect) = 0;
	virtual void elementSubmitAddPollOption(FullMsgId context) = 0;
	virtual void elementOpenPhoto(
		not_null<PhotoData*> photo,
		FullMsgId context) = 0;
	virtual void elementOpenDocument(
		not_null<DocumentData*> document,
		FullMsgId context,
		bool showInMediaView = false) = 0;
	[[nodiscard]] virtual QRect elementViewport(not_null<const Element*>) {
		return {};
	}
	virtual bool elementScrollToLocalY(
		not_null<const Element*> view,
		int localTop) = 0;
	virtual void elementCancelUpload(const FullMsgId &context) = 0;
	virtual void elementShowTooltip(
		const TextWithEntities &text,
		Fn<void()> hiddenCallback) = 0;
	virtual void elementShowHiddenSenderTooltip(
		FullMsgId itemId,
		const TextWithEntities &text) = 0;
	virtual bool elementAnimationsPaused() = 0;
	virtual bool elementHideReply(not_null<const Element*> view) = 0;
	virtual bool elementShownUnread(not_null<const Element*> view) = 0;
	virtual void elementSendBotCommand(
		const QString &command,
		const FullMsgId &context) = 0;
	virtual void elementSearchInList(
		const QString &query,
		const FullMsgId &context) = 0;
	virtual void elementHandleViaClick(not_null<UserData*> bot) = 0;
	virtual ElementChatMode elementChatMode() = 0;
	virtual bool elementBubblelessIncoming() {
		return false;
	}
	virtual not_null<Ui::PathShiftGradient*> elementPathShiftGradient() = 0;
	virtual void elementReplyTo(const FullReplyTo &to) = 0;
	virtual void elementStartInteraction(not_null<const Element*> view) = 0;
	virtual void elementStartPremium(
		not_null<const Element*> view,
		Element *replacing) = 0;
	virtual void elementCancelPremium(not_null<const Element*> view) = 0;
	virtual void elementStartEffect(
		not_null<const Element*> view,
		Element *replacing) = 0;
	virtual QString elementAuthorRank(not_null<const Element*> view) = 0;
	virtual bool elementHideTopicButton(not_null<const Element*> view) = 0;
	virtual GramReadLine *elementGramReadLine() = 0;
	virtual Api::ReadMetricTag elementReadMetricTag(
		not_null<HistoryItem*> item);

	[[nodiscard]] virtual Fn<bool(QRect)> elementEmojiRepaint(
		not_null<const Element*> view,
		const QPainter &p) const;

	virtual ~ElementDelegate() {
	}

};

[[nodiscard]] std::unique_ptr<Ui::PathShiftGradient> MakePathShiftGradient(
	not_null<const Ui::ChatStyle*> st,
	Fn<void()> update);

class DefaultElementDelegate : public ElementDelegate {
public:
	bool elementUnderCursor(not_null<const Element*> view) override;
	SelectionModeResult elementInSelectionMode(const Element *view) override;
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

};

class SimpleElementDelegate : public DefaultElementDelegate {
public:
	SimpleElementDelegate(
		not_null<Window::SessionController*> controller,
		Fn<void()> update);
	~SimpleElementDelegate();

	bool elementAnimationsPaused() override;
	not_null<Ui::PathShiftGradient*> elementPathShiftGradient() override;

protected:
	[[nodiscard]] not_null<Window::SessionController*> controller() const {
		return _controller;
	}

private:
	const not_null<Window::SessionController*> _controller;
	const std::unique_ptr<Ui::PathShiftGradient> _pathGradient;

};

TextSelection UnshiftItemSelection(
	TextSelection selection,
	uint16 byLength);
TextSelection ShiftItemSelection(
	TextSelection selection,
	uint16 byLength);
TextSelection UnshiftItemSelection(
	TextSelection selection,
	const Ui::Text::String &byText);
TextSelection ShiftItemSelection(
	TextSelection selection,
	const Ui::Text::String &byText);
[[nodiscard]] std::pair<int64, int64> ApplyModificationsFrom(
	int64 from,
	int64 to,
	const Ui::Text::String &text);
[[nodiscard]] TextSelection ApplyModificationsFrom(
	TextSelection result,
	const Ui::Text::String &text);

QString DateTooltipText(not_null<Element*> view);

// Any HistoryView::Element can have this Component for
// displaying the unread messages bar above the message.
struct UnreadBar : RuntimeComponent<UnreadBar, Element> {
	void init(const QString &string);

	static int height();
	static int marginTop();

	void paint(
		QPainter &p,
		const PaintContext &context,
		int y,
		int w,
		ElementChatMode mode) const;

	QString text;
	int width = 0;
	rpl::lifetime lifetime;

};

// Any HistoryView::Element can have this Component for
// displaying the day mark above the message.
struct DateBadge : RuntimeComponent<DateBadge, Element> {
	void init(const QString &date);

	int height() const;
	void paint(
		QPainter &p,
		not_null<const Ui::ChatStyle*> st,
		int y,
		int w,
		bool chatWide) const;

	QString text;
	int width = 0;

};

struct ForumThreadBar : RuntimeComponent<ForumThreadBar, Element> {
	void init(
		not_null<PeerData*> parentChat,
		not_null<Data::Thread*> thread);

	int height() const;
	void paint(
		QPainter &p,
		not_null<const Ui::ChatStyle*> st,
		int y,
		int w,
		bool chatWide,
		bool skipPatternLine) const;
	static int PaintForGetWidth(
		QPainter &p,
		not_null<const Ui::ChatStyle*> st,
		not_null<Element*> itemView,
		Ui::PeerUserpicView &userpicView,
		int y,
		int w,
		bool chatWide);

	base::weak_ptr<Data::Thread> thread;
	Ui::Text::String text;
	mutable Ui::PeerUserpicView view;
	int width = 0;

private:
	static void Paint(
		QPainter &p,
		not_null<const Ui::ChatStyle*> st,
		not_null<Data::Thread*> thread,
		const Ui::Text::String &text,
		int width,
		Ui::PeerUserpicView &view,
		int y,
		int w,
		bool chatWide,
		bool skipPatternLine);

};

// Any HistoryView::Element can have this Component for
// displaying some text in layout of a service message above the message.
struct ServicePreMessage : RuntimeComponent<ServicePreMessage, Element> {
	void init(
		not_null<Element*> view,
		PreparedServiceText string,
		ClickHandlerPtr fullClickHandler,
		std::unique_ptr<Media> media,
		bool below);

	int resizeToWidth(int newWidth, ElementChatMode mode);

	void paint(
		QPainter &p,
		const PaintContext &context,
		QRect g,
		ElementChatMode mode) const;
	[[nodiscard]] ClickHandlerPtr textState(
		QPoint point,
		const StateRequest &request,
		QRect g) const;

	std::unique_ptr<Media> media;
	Ui::Text::String text;
	ClickHandlerPtr handler;
	int width = 0;
	int height = 0;
	bool below = false;

};

struct FakeBotAboutTop : RuntimeComponent<FakeBotAboutTop, Element> {
	void init();

	Ui::Text::String text;
	int maxWidth = 0;
	int height = 0;
};

struct EphemeralBadge : RuntimeComponent<EphemeralBadge, Element> {
	void init(not_null<const Element*> view);

	Ui::Text::String text;
	UserData *receiver = nullptr;
	int maxWidth = 0;
	int height = 0;
};

struct PurchasedTag : RuntimeComponent<PurchasedTag, Element> {
	Ui::Text::String text;
};

struct ViewAddedMargins : RuntimeComponent<ViewAddedMargins, Element> {
	int top = 0;
	int bottom = 0;
};

struct TopicButton {
	std::unique_ptr<Ui::RippleAnimation> ripple;
	ClickHandlerPtr link;
	Ui::Text::String name;
	QPoint lastPoint;
	int nameVersion = 0;
};

struct SelectedQuote {
	HistoryItem *item = nullptr;
	MessageHighlightId highlight;
	bool overflown = false;

	explicit operator bool() const {
		return item && (!highlight.quote.empty() || highlight.richQuote);
	}
	friend inline bool operator==(SelectedQuote, SelectedQuote) = default;
};

class Element
	: public Object
	, public RuntimeComposer<Element>
	, public ClickHandlerHost
	, public base::has_weak_ptr {
public:
	enum class Flag : uint16 {
		ServiceMessage           = 0x0001,
		NeedsResize              = 0x0002,
		AttachedToPrevious       = 0x0004,
		AttachedToNext           = 0x0008,
		BubbleAttachedToPrevious = 0x0010,
		BubbleAttachedToNext     = 0x0020,
		HiddenByGroup            = 0x0040,
		SpecialOnlyEmoji         = 0x0080,
		CustomEmojiRepainting    = 0x0100,
		ScheduledUntilOnline     = 0x0200,
		TopicRootReply           = 0x0400,
		MediaOverriden           = 0x0800,
		HeavyCustomEmoji         = 0x1000,
		SummaryShown             = 0x2000,
		UnavailableReasonShown   = 0x4000,
		Bubbleless               = 0x8000,
	};
	using Flags = base::flags<Flag>;
	friend inline constexpr auto is_flag_type(Flag) { return true; }

	Element(
		not_null<ElementDelegate*> delegate,
		not_null<HistoryItem*> data,
		Element *replacing,
		Flag serviceFlag);

	[[nodiscard]] virtual bool embedReactionsInBubble() const;

	[[nodiscard]] not_null<ElementDelegate*> delegate() const;
	[[nodiscard]] not_null<HistoryItem*> data() const;
	[[nodiscard]] not_null<History*> history() const;
	[[nodiscard]] Media *media() const;
	[[nodiscard]] bool hasCommentsButton() const;
	[[nodiscard]] ReplyKeyboard *inlineReplyKeyboard() const;
	[[nodiscard]] Context context() const;
	void refreshDataId();
	virtual void refreshBubbleless() {
	}

	[[nodiscard]] PeerData *displayFrom() const;

	[[nodiscard]] uint8 colorIndex() const;
	[[nodiscard]] auto colorCollectible() const
		-> const std::shared_ptr<Ui::ColorCollectible> &;

	[[nodiscard]] uint8 contentColorIndex() const;
	[[nodiscard]] DocumentId contentBackgroundEmojiId() const;
	[[nodiscard]] auto contentColorCollectible() const
		-> const std::shared_ptr<Ui::ColorCollectible> &;

	[[nodiscard]] QDateTime dateTime() const;

	[[nodiscard]] int y() const;
	void setY(int y);

	[[nodiscard]] virtual int marginTop() const = 0;
	[[nodiscard]] virtual int marginBottom() const = 0;

	void addVerticalMargins(int top, int bottom);

	void mediaHeightChanged(int delta);
	void setPendingResize();
	[[nodiscard]] bool pendingResize() const;
	[[nodiscard]] bool isUnderCursor() const;

	[[nodiscard]] bool isLastAndSelfMessage() const;

	[[nodiscard]] bool isAttachedToPrevious() const;
	[[nodiscard]] bool isAttachedToNext() const;
	[[nodiscard]] bool isBubbleAttachedToPrevious() const;
	[[nodiscard]] bool isBubbleAttachedToNext() const;

	[[nodiscard]] bool isTopicRootReply() const;

	[[nodiscard]] bool bubbleless() const;
	[[nodiscard]] const style::margins &bubblePadding() const;
	[[nodiscard]] bool hasPlainNameLine() const;
	[[nodiscard]] virtual bool hasPlainReply() const {
		return false;
	}
	[[nodiscard]] QRect plainUserpicGeometry() const;
	[[nodiscard]] int plainReplyHeight() const;
	[[nodiscard]] int plainLinesHeight() const;
	[[nodiscard]] bool hidesBottomInfo() const;
	[[nodiscard]] int skipBlockWidth() const;
	[[nodiscard]] int skipBlockHeight() const;
	[[nodiscard]] virtual int infoWidth() const;
	[[nodiscard]] virtual int bottomInfoFirstLineWidth() const;
	[[nodiscard]] virtual bool bottomInfoIsWide() const;

	[[nodiscard]] bool isHiddenByGroup() const;
	[[nodiscard]] virtual bool isHidden() const;

	[[nodiscard]] bool isIsolatedEmoji() const {
		return (_flags & Flag::SpecialOnlyEmoji)
			&& _text.isIsolatedEmoji();
	}
	[[nodiscard]] bool isOnlyCustomEmoji() const {
		return (_flags & Flag::SpecialOnlyEmoji)
			&& _text.isOnlyCustomEmoji();
	}

	[[nodiscard]] HistoryItem *textItem() const;
	[[nodiscard]] Ui::Text::IsolatedEmoji isolatedEmoji() const;
	[[nodiscard]] Ui::Text::OnlyCustomEmoji onlyCustomEmoji() const;
	void skipInactiveTextAppearing();

	[[nodiscard]] OnlyEmojiAndSpaces isOnlyEmojiAndSpaces() const;

	// For blocks context this should be called only from recountAttachToPreviousInBlocks().
	void setAttachToPrevious(bool attachToNext, Element *previous = nullptr);

	// For blocks context this should be called only from recountAttachToPreviousInBlocks()
	// of the next item or when the next item is removed through nextInBlocksRemoved() call.
	void setAttachToNext(bool attachToNext, Element *next = nullptr);

	// For blocks context this should be called only from recountDisplayDate().
	void setDisplayDate(bool displayDate);
	void setServicePreMessage(
		PreparedServiceText text,
		ClickHandlerPtr fullClickHandler = nullptr,
		std::unique_ptr<Media> media = nullptr);
	void setServicePostMessage(
		PreparedServiceText text,
		ClickHandlerPtr fullClickHandler = nullptr,
		std::unique_ptr<Media> media = nullptr);

	bool computeIsAttachToPrevious(not_null<Element*> previous);

	void createUnreadBar(rpl::producer<QString> text);
	void destroyUnreadBar();

	[[nodiscard]] int displayedDateHeight() const;
	[[nodiscard]] bool displayDate() const;
	[[nodiscard]] bool isInOneDayWithPrevious() const;

	[[nodiscard]] bool displayForumThreadBar() const;
	[[nodiscard]] bool isInOneBunchWithPrevious() const;
	void refreshForumThreadBar(Element *previous, bool enabled);

	virtual void draw(QPainter &p, PaintContext context) const = 0;
	[[nodiscard]] virtual PointState pointState(QPoint point) const = 0;
	[[nodiscard]] virtual TextState textState(
		QPoint point,
		StateRequest request) const = 0;
	virtual void updatePressed(QPoint point) = 0;
	virtual void drawInfo(
		QPainter &p,
		const PaintContext &context,
		int right,
		int bottom,
		int width,
		InfoDisplayType type) const;
	virtual TextState bottomInfoTextState(
		int right,
		int bottom,
		QPoint point,
		InfoDisplayType type) const;
	[[nodiscard]] virtual MessageSelection selectionFromStates(
		const TextState &anchor,
		const TextState &current,
		TextSelectType type) const;
	virtual TextForMimeData selectedText(TextSelection selection) const = 0;
	virtual TextForMimeData selectedText(
		const MessageSelection &selection) const;
	[[nodiscard]] Iv::RichPageBlocksSlice selectedRichBlocks(
		const MessageSelection &selection,
		bool leafAlone = false) const;
	[[nodiscard]] std::optional<Iv::BuiltRichQuote> selectedRichQuote(
		const MessageSelection &selection) const;
	[[nodiscard]] SelectedQuote selectedReplyQuote(
		const MessageSelection &selection) const;
	virtual SelectedQuote selectedQuote(
		TextSelection selection) const = 0;
	virtual SelectedQuote selectedQuote(
		const MessageSelection &selection) const;
	virtual TextSelection selectionFromQuote(
		const SelectedQuote &quote) const = 0;
	[[nodiscard]] Ui::ChatPaintRichQuote richSelectionFromQuote(
		const SelectedQuote &quote) const;
	[[nodiscard]] virtual HighlightYRange richQuoteHighlightYRange(
		const Ui::ChatPaintRichQuote &quote) const;
	[[nodiscard]] virtual TextSelection adjustSelection(
		TextSelection selection,
		TextSelectType type) const;
	[[nodiscard]] virtual MessageSelection adjustSelection(
		const MessageSelection &selection,
		TextSelectType type) const;
	[[nodiscard]] virtual bool selectionContains(
		const MessageSelection &selection,
		const TextState &state) const;

	[[nodiscard]] static SelectedQuote FindSelectedQuote(
		const Ui::Text::String &text,
		TextSelection selection,
		not_null<HistoryItem*> item);
	[[nodiscard]] static TextSelection FindSelectionFromQuote(
		const Ui::Text::String &text,
		const SelectedQuote &quote);

	[[nodiscard]] virtual auto reactionButtonParameters(
		QPoint position,
		const TextState &reactionState) const -> Reactions::ButtonParameters;
	[[nodiscard]] virtual auto replyButtonParameters(
		QPoint position,
		const TextState &replyState) const -> ReplyButton::ButtonParameters;
	[[nodiscard]] virtual int reactionsOptimalWidth() const;

	// ClickHandlerHost interface.
	void clickHandlerActiveChanged(
		const ClickHandlerPtr &handler,
		bool active) override;
	void clickHandlerPressedChanged(
		const ClickHandlerPtr &handler,
		bool pressed) override;

	// hasFromPhoto() returns true even if we don't display the photo
	// but we need to skip a place at the left side for this photo
	[[nodiscard]] virtual bool hasFromPhoto() const;
	[[nodiscard]] virtual bool displayFromPhoto() const;
	[[nodiscard]] virtual bool hasFromName() const;
	[[nodiscard]] bool displayReply() const;
	[[nodiscard]] const Reply *headerReply() const;
	[[nodiscard]] virtual bool displayFromName() const;
	[[nodiscard]] virtual TopicButton *displayedTopicButton() const;
	[[nodiscard]] virtual bool displayForwardedFrom() const;
	[[nodiscard]] const HistoryMessageForwarded *headerForwarded() const;
	[[nodiscard]] virtual bool hasOutLayout() const;
	[[nodiscard]] bool hasRightLayout() const;
	[[nodiscard]] virtual bool drawBubble() const;
	[[nodiscard]] virtual bool hasBubble() const;
	[[nodiscard]] virtual bool unwrapped() const;
	[[nodiscard]] virtual int minWidthForMedia() const {
		return 0;
	}
	[[nodiscard]] virtual std::optional<QSize> rightActionSize() const;
	virtual void drawRightAction(
		QPainter &p,
		const PaintContext &context,
		int left,
		int top,
		int outerWidth) const;
	[[nodiscard]] virtual ClickHandlerPtr rightActionLink(
		std::optional<QPoint> pressPoint) const;
	[[nodiscard]] virtual TimeId displayedEditDate() const;
	[[nodiscard]] virtual bool hasVisibleText() const;
	[[nodiscard]] int textualMaxWidth() const;
	virtual void applyGroupAdminChanges(
		const base::flat_set<UserId> &changes) {
	}
	[[nodiscard]] virtual bool toggleSelectionByHandlerClick(
		const ClickHandlerPtr &handler) const;
	[[nodiscard]] virtual bool allowTextSelectionByHandler(
		const ClickHandlerPtr &handler,
		bool fromTouch) const;

	[[nodiscard]] bool usesBubblePattern(const PaintContext &context) const;

	struct VerticalRepaintRange {
		int top = 0;
		int height = 0;
	};
	[[nodiscard]] VerticalRepaintRange verticalRepaintRange() const;

	[[nodiscard]] virtual bool isSignedAuthorElided() const;

	virtual void itemDataChanged();
	void itemTextUpdated();
	void blockquoteExpandChanged();

	virtual void unloadHeavyPart();
	virtual void unloadTextLayout() {
	}
	[[nodiscard]] virtual bool hasTextLayout() const {
		return false;
	}
	void checkHeavyPart();

	void paintCustomHighlight(
		QPainter &p,
		const PaintContext &context,
		int y,
		int height,
		not_null<const HistoryItem*> item) const;

	// Legacy blocks structure.
	[[nodiscard]] HistoryBlock *block();
	[[nodiscard]] const HistoryBlock *block() const;
	void attachToBlock(not_null<HistoryBlock*> block, int index);
	void removeFromBlock(
		Data::ViewRemovalReason reason = Data::ViewRemovalReason::Removed);
	void refreshInBlock();
	void setIndexInBlock(int index);
	[[nodiscard]] int indexInBlock() const;
	[[nodiscard]] Element *previousInBlocks() const;
	[[nodiscard]] Element *previousDisplayedInBlocks() const;
	[[nodiscard]] Element *nextInBlocks() const;
	[[nodiscard]] Element *nextDisplayedInBlocks() const;
	void previousInBlocksChanged();
	void nextInBlocksRemoved();

	[[nodiscard]] virtual QRect effectIconGeometry() const;
	[[nodiscard]] virtual QRect countGeometry() const = 0;
	[[nodiscard]] virtual QRect innerGeometry() const = 0;
	[[nodiscard]] virtual QPoint mediaTopLeft() const;

	void customEmojiRepaint();
	void prepareCustomEmojiPaint(const Ui::Text::String &text) const;
	void prepareCustomEmojiPaint(
		const Reactions::InlineList &reactions) const;
	void clearCustomEmojiRepaint() const;
	void hideSpoilers();
	void repaint(QRect r = QRect()) const;

	[[nodiscard]] ClickHandlerPtr fromPhotoLink() const {
		return fromLink();
	}

	[[nodiscard]] bool markSponsoredViewed(int shownFromTop) const;

	virtual void animateReaction(Ui::ReactionFlyAnimationArgs &&args) = 0;
	void animateUnreadReactions();
	[[nodiscard]] auto takeReactionAnimations()
	-> base::flat_map<
		Data::ReactionId,
		std::unique_ptr<Ui::ReactionFlyAnimation>>;

	[[nodiscard]] virtual auto takeEffectAnimation()
	-> std::unique_ptr<Ui::ReactionFlyAnimation>;

	void overrideMedia(std::unique_ptr<Media> media);
	void overrideRightBadge(const QString &text, BadgeRole role);

	[[nodiscard]] not_null<PurchasedTag*> enforcePurchasedTag();

	[[nodiscard]] static int AdditionalSpaceForSelectionCheckbox(
		not_null<const Element*> view,
		QRect countedGeometry = QRect());

	virtual bool consumeHorizontalScroll(
			QPoint position,
			int delta,
			Qt::ScrollPhase phase) {
		return false;
	}
	[[nodiscard]] virtual bool canConsumeHorizontalScroll(
			QPoint position,
			int delta) const {
		return false;
	}

	virtual ~Element();

	static void Hovered(Element *view);
	[[nodiscard]] static Element *Hovered();
	static void Pressed(Element *view);
	[[nodiscard]] static Element *Pressed();
	static void HoveredLink(Element *view);
	[[nodiscard]] static Element *HoveredLink();
	static void PressedLink(Element *view);
	[[nodiscard]] static Element *PressedLink();
	static void Moused(Element *view);
	[[nodiscard]] static Element *Moused();
	static void ClearGlobal();

protected:
	void paintHighlight(
		QPainter &p,
		const PaintContext &context,
		int geometryHeight) const;
	void paintSwipeReplyIcon(
		QPainter &p,
		const PaintContext &context,
		QRect g) const;

	[[nodiscard]] ClickHandlerPtr fromLink() const;

	[[nodiscard]] virtual bool hasHeavyPart() const;
	virtual void refreshDataIdHook();

	[[nodiscard]] const Ui::Text::String &text() const;
	[[nodiscard]] HistoryMessageRichPage *richpage();
	[[nodiscard]] const HistoryMessageRichPage *richpage() const;
	[[nodiscard]] int richPageWidthFor(int textWidth) const;
	[[nodiscard]] int textHeightFor(int textWidth) const;
	[[nodiscard]] int textRealWidth() const { return _textRealWidth; }
	[[nodiscard]] bool unavailableReasonShown() const {
		return (_flags & Flag::UnavailableReasonShown) && !_text.isNull();
	}
	void validateText();
	void invalidateTextSizeCache();
	void validateTextSkipBlock(bool has, int width, int height);
	void validateInlineKeyboard(HistoryMessageReplyMarkup *markup);

	void clearSpecialOnlyEmoji();
	void checkSpecialOnlyEmoji();

	[[nodiscard]] bool setBubbleless(bool bubbleless);

	void setupReactions(Element *replacing);
	void refreshReactions();
	bool updateReactions();

	std::unique_ptr<Reactions::InlineList> _reactions;

private:
	void recountThreadBarInBlocks();

	// This should be called only from previousInBlocksChanged()
	// to add required bits to the Composer mask
	// after that always use Has<DateBadge>().
	void recountDisplayDateInBlocks();

	// This should be called only from previousInBlocksChanged() or when
	// DateBadge or UnreadBar or MonoforumSenderBar bit
	// is changed in the Composer mask then the result
	// should be cached in a client side flag
	// HistoryView::Element::Flag::AttachedToPrevious.
	void recountAttachToPreviousInBlocks();

	void refreshEphemeralBadge();

	[[nodiscard]] bool countIsTopicRootReply() const;

	QSize countOptimalSize() final override;
	QSize countCurrentSize(int newWidth) final override;

	virtual QSize performCountOptimalSize() = 0;
	virtual QSize performCountCurrentSize(int newWidth) = 0;
	virtual void invalidateTextDependentCache() {
	}

	void refreshMedia(Element *replacing);
	void setTextWithLinks(
		const TextWithEntities &text,
		const std::vector<ClickHandlerPtr> &links = {});
	void setReactions(std::unique_ptr<Reactions::InlineList> list);

	struct TextWithLinks {
		TextWithEntities text;
		std::vector<ClickHandlerPtr> links;
	};
	[[nodiscard]] TextWithLinks contextDependentServiceText();

	const not_null<ElementDelegate*> _delegate;
	const not_null<HistoryItem*> _data;
	HistoryBlock *_block = nullptr;
	std::unique_ptr<Media> _media;
	mutable ClickHandlerPtr _fromLink;
	const QDateTime _dateTime;

	HistoryItem *_textItem = nullptr;
	mutable Ui::Text::String _text;
	mutable uint32 _textWidth : 16 = 0;
	mutable uint32 _textRealWidth : 16 = 0;
	mutable int _textHeight = 0;

	int _y = 0;
	int _indexInBlock = -1;

	mutable Flags _flags = Flag(0);
	Context _context = Context();

};

[[nodiscard]] int FindViewY(
	not_null<Element*> view,
	uint16 symbol,
	int yfrom = 0);

[[nodiscard]] int FindViewTaskY(
	not_null<Element*> view,
	int taskId,
	int yfrom = 0);

[[nodiscard]] int FindViewPollOptionY(
	not_null<Element*> view,
	const QByteArray &option,
	int yfrom = 0);

struct HighlightYRange {
	int begin = 0;
	int end = 0;

	explicit operator bool() const {
		return begin != end;
	}
};

[[nodiscard]] HighlightYRange FindHighlightYRange(
	not_null<Element*> view,
	const Ui::ChatPaintHighlight &highlight);

[[nodiscard]] int AdjustScrollForRange(
	int viewTop,
	int available,
	HighlightYRange range);

[[nodiscard]] Window::SessionController *ExtractController(
	const ClickContext &context);

[[nodiscard]] TextSelection FindSearchQueryHighlight(
	const QString &text,
	const QString &query);

[[nodiscard]] TextSelection FindSearchQueryHighlight(
	const QString &text,
	QStringView lower);

} // namespace HistoryView
