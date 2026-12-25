/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/weak_ptr.h"
#include "layout/layout_selection.h"
#include "ui/chat/chat_style_radius.h"
#include "ui/controls/swipe_handler_data.h"
#include "ui/style/style_core_palette.h"
#include "ui/cached_round_corners.h"

#include "styles/style_basic.h"
#include "styles/style_iv.h"

#include <memory>
#include <vector>

enum class ImageRoundRadius;

namespace HistoryView {
struct MessageSelection;
} // namespace HistoryView

namespace Iv {
struct RichPage;
} // namespace Iv

namespace style {
struct TwoIconButton;
struct ScrollArea;
} // namespace style

namespace Ui::Text {
class CustomEmoji;
} // namespace Ui::Text

namespace Wallet {
class CardAngle;
} // namespace Wallet

namespace Ui {

class ChatTheme;
class ChatStyle;
struct BubblePattern;
struct ReactionBackgroundCache;

enum class ChatSurface : uchar {
	Wallpaper,
	Page,
};

inline constexpr auto kColorPatternsCount = Text::kMaxQuoteOutlines;
inline constexpr auto kColorIndexCount = uint8(1 << 6);
inline constexpr auto kSimpleColorIndexCount = uint8(7);

inline constexpr auto kDefaultBgOpacity = 0.12;
inline constexpr auto kDefaultOutline1Opacity = 0.9;
inline constexpr auto kDefaultOutline2Opacity = 0.3;
inline constexpr auto kDefaultOutline3Opacity = 0.6;
inline constexpr auto kDefaultOutlineOpacitySecond = 0.5;

struct MessageStyle {
	CornersPixmaps msgBgCornersSmall;
	CornersPixmaps msgBgCornersLarge;
	style::color msgBg;
	style::color msgShadow;
	style::color msgServiceFg;
	style::color msgDateFg;
	style::color msgFileThumbLinkFg;
	style::color msgFileBg;
	style::color msgReplyBarColor;
	style::color msgWaveformActive;
	style::color msgWaveformInactive;
	style::color historyTextFg;
	style::color historyFileNameFg;
	style::color historyFileRadialFg;
	style::color mediaFg;
	style::TextPalette textPalette;
	style::TextPalette semiboldPalette;
	style::TextPalette fwdTextPalette;
	style::TextPalette replyTextPalette;
	style::Markdown richPageStyle;
	style::icon tailLeft = { Qt::Uninitialized };
	style::icon tailRight = { Qt::Uninitialized };
	style::icon historyRepliesIcon = { Qt::Uninitialized };
	style::icon historyViewsIcon = { Qt::Uninitialized };
	style::icon historyPinIcon = { Qt::Uninitialized };
	style::icon historySilentIcon = { Qt::Uninitialized };
	style::icon historySentIcon = { Qt::Uninitialized };
	style::icon historyReceivedIcon = { Qt::Uninitialized };
	style::icon historyPsaIcon = { Qt::Uninitialized };
	style::icon historyEphemeralIcon = { Qt::Uninitialized };
	style::icon historyCommentsOpen = { Qt::Uninitialized };
	style::icon historyComments = { Qt::Uninitialized };
	style::icon historyCallArrow = { Qt::Uninitialized };
	style::icon historyCallArrowMissed = { Qt::Uninitialized };
	style::icon historyCallIcon = { Qt::Uninitialized };
	style::icon historyCallCameraIcon = { Qt::Uninitialized };
	style::icon historyCallGroupIcon = { Qt::Uninitialized };
	style::icon historyFilePlay = { Qt::Uninitialized };
	style::icon historyFileWaiting = { Qt::Uninitialized };
	style::icon historyFileDownload = { Qt::Uninitialized };
	style::icon historyFileCancel = { Qt::Uninitialized };
	style::icon historyFilePause = { Qt::Uninitialized };
	style::icon historyFileImage = { Qt::Uninitialized };
	style::icon historyFileDocument = { Qt::Uninitialized };
	style::icon historyAudioDownload = { Qt::Uninitialized };
	style::icon historyAudioCancel = { Qt::Uninitialized };
	style::icon historyQuizTimer = { Qt::Uninitialized };
	style::icon historyQuizExplain = { Qt::Uninitialized };
	style::icon historyPollChosen = { Qt::Uninitialized };
	style::icon historyPollChoiceRight = { Qt::Uninitialized };
	style::icon historyTranscribeIcon = { Qt::Uninitialized };
	style::icon historyTranscribeLock = { Qt::Uninitialized };
	style::icon historyTranscribeHide = { Qt::Uninitialized };
	style::icon historyVoiceMessageTTL = { Qt::Uninitialized };
	style::icon liveLocationLongIcon = { Qt::Uninitialized };
	std::array<
		std::unique_ptr<Text::QuotePaintCache>,
		kColorPatternsCount> quoteCache;
	std::array<
		std::unique_ptr<Text::QuotePaintCache>,
		kColorPatternsCount> replyCache;
	std::unique_ptr<Text::QuotePaintCache> preCache;
};

struct MessageImageStyle {
	CornersPixmaps msgDateImgBgCorners;
	CornersPixmaps msgServiceBgCornersSmall;
	CornersPixmaps msgServiceBgCornersLarge;
	CornersPixmaps msgShadowCornersSmall;
	CornersPixmaps msgShadowCornersLarge;
	style::color msgServiceBg;
	style::color msgDateImgBg;
	style::color msgShadow;
	style::color historyFileThumbRadialFg;
	style::icon historyFileThumbPlay = { Qt::Uninitialized };
	style::icon historyFileThumbWaiting = { Qt::Uninitialized };
	style::icon historyFileThumbDownload = { Qt::Uninitialized };
	style::icon historyFileThumbCancel = { Qt::Uninitialized };
	style::icon historyFileThumbPause = { Qt::Uninitialized };
	style::icon historyVideoDownload = { Qt::Uninitialized };
	style::icon historyVideoCancel = { Qt::Uninitialized };
	style::icon historyVideoMessageMute = { Qt::Uninitialized };
	style::icon historyVideoMessageTtlIcon = { Qt::Uninitialized };
	style::icon historyPageEnlarge = { Qt::Uninitialized };
};

struct ColorCollectible {
	uint64 collectibleId = 0;
	uint64 giftEmojiId = 0;
	uint64 backgroundEmojiId = 0;
	QColor accentColor;
	std::vector<QColor> strip;
	QColor darkAccentColor;
	std::vector<QColor> darkStrip;

	friend inline bool operator==(
		const ColorCollectible &,
		const ColorCollectible &) = default;
};

struct ColorCollectiblePtrCompare {
	bool operator()(
			const std::weak_ptr<ColorCollectible> &a,
			const std::weak_ptr<ColorCollectible> &b) const {
		return a.owner_before(b);
	}
};

struct ReactionPaintInfo {
	QPoint position;
	QPoint effectOffset;
	Fn<QRect(QPainter&)> effectPaint;
};

struct BackgroundEmojiCache {
	QColor color;
	std::array<QImage, 3> frames;
};

struct BackgroundEmojiData {
	std::unique_ptr<Text::CustomEmoji> emoji;
	QImage firstFrameMask;
	base::flat_map<int, BackgroundEmojiCache> caches;
	base::flat_map<
		std::weak_ptr<ColorCollectible>,
		BackgroundEmojiCache,
		ColorCollectiblePtrCompare> collectibleCaches;
	std::unique_ptr<Text::CustomEmoji> gift;
	QImage firstGiftFrame;

	[[nodiscard]] static int CacheIndex(
		bool selected,
		bool outbg,
		bool inbubble,
		uint8 colorIndexPlusOne);
};

struct ChatPaintRichQuote {
	std::shared_ptr<const Iv::RichPage> page;
	int from = 0;
	int till = 0;

	explicit operator bool() const {
		return page && (from < till);
	}
};

struct ChatPaintHighlight {
	float64 opacity = 0.;
	float64 collapsion = 0.;
	TextSelection range;
	int todoItemId = 0;
	QByteArray pollOption;
	ChatPaintRichQuote richQuote;
};

struct ChatPaintContext {
	not_null<const ChatStyle*> st;
	not_null<const style::TextPalette*> textPalette = &st::defaultTextPalette;
	const BubblePattern *bubblesPattern = nullptr;
	std::optional<QColor> bubblesPatternAverage;
	std::optional<QColor> backgroundAverage;
	ReactionPaintInfo *reactionInfo = nullptr;
	QRect viewport;
	QRect area;
	QRect clip;
	TextSelection selection;
	bool fullMessageSelected = false;
	const HistoryView::MessageSelection *messageSelection = nullptr;
	ChatPaintHighlight highlight;
	QPainterPath *highlightPathCache = nullptr;
	QRect highlightInterpolateTo;
	crl::time now = 0;
	Ui::Controls::SwipeContextData gestureHorizontal;

	void translate(int x, int y) {
		viewport.translate(x, y);
		area.translate(x, y);
		clip.translate(x, y);
		highlightInterpolateTo.translate(x, y);
	}
	void translate(QPoint point) {
		translate(point.x(), point.y());
	}

	[[nodiscard]] bool selected() const {
		return fullMessageSelected;
	}
	[[nodiscard]] not_null<const MessageStyle*> messageStyle() const;
	[[nodiscard]] not_null<const MessageImageStyle*> imageStyle() const;
	[[nodiscard]] not_null<Text::QuotePaintCache*> quoteCache(
		const std::shared_ptr<ColorCollectible> &colorCollectible,
		uint8 colorIndex) const;

	[[nodiscard]] ChatPaintContext translated(int x, int y) const {
		auto result = *this;
		result.translate(x, y);
		return result;
	}
	[[nodiscard]] ChatPaintContext translated(QPoint point) const {
		return translated(point.x(), point.y());
	}
	[[nodiscard]] ChatPaintContext withSelection(
			TextSelection selection) const {
		return withSelectionState(
			selection,
			(selection == FullSelection),
			nullptr);
	}
	[[nodiscard]] ChatPaintContext withSelectionState(
			TextSelection selection,
			bool fullMessageSelected,
			const HistoryView::MessageSelection *messageSelection) const {
		auto result = *this;
		result.selection = selection;
		result.fullMessageSelected = fullMessageSelected;
		result.messageSelection = messageSelection;
		return result;
	}
	[[nodiscard]] auto computeHighlightCache() const
	-> std::optional<Ui::Text::HighlightInfoRequest> {
		if (highlight.range.empty() || highlight.collapsion <= 0.) {
			return {};
		}
		return Ui::Text::HighlightInfoRequest{
			.range = highlight.range,
			.interpolateTo = highlightInterpolateTo,
			.interpolateProgress = (1. - highlight.collapsion),
			.outPath = highlightPathCache,
		};
	};


	// This is supported only in unwrapped media and text messages for now.
	enum class SkipDrawingParts {
		None,
		Content,
		Surrounding,
		Bubble,
	};
	SkipDrawingParts skipDrawingParts = SkipDrawingParts::None;

	bool skipSelectionCheck = false;
	bool outbg = false;
	bool paused = false;

};

struct ChatPaintContextArgs {
	not_null<ChatTheme*> theme;
	QRect clip;
	QPoint visibleAreaPositionGlobal;
	int visibleAreaTop = 0;
	int visibleAreaWidth = 0;
	int visibleAreaHeight = 0;
};

[[nodiscard]] int HistoryServiceMsgRadius();
[[nodiscard]] int HistoryServiceMsgInvertedRadius();
[[nodiscard]] int HistoryServiceMsgInvertedShrink();

struct ColorIndexData {
	std::array<uint32, kColorPatternsCount> light = {};
	std::array<uint32, kColorPatternsCount> dark = {};

	friend inline bool operator==(
		const ColorIndexData&,
		const ColorIndexData&) = default;
};

struct ColorIndicesCompressed {
	std::shared_ptr<std::array<ColorIndexData, kColorIndexCount>> colors;
};

[[nodiscard]] int ColorPatternIndex(
	const ColorIndicesCompressed &indices,
	uint8 colorIndex,
	bool dark);

struct ColorIndexValues {
	std::array<QColor, kColorPatternsCount> outlines;
	QColor name;
	QColor bg;
};

[[nodiscard]] ColorIndexValues SimpleColorIndexValues(
	QColor color,
	int patternIndex);
[[nodiscard]] std::vector<Text::SpecialColor> SyntaxHighlightColors(
	not_null<const style::palette*> palette);

class ChatStyle final
	: public style::palette
	, public base::has_weak_ptr {
public:
	explicit ChatStyle(rpl::producer<ColorIndicesCompressed> colorIndices);
	explicit ChatStyle(not_null<const style::palette*> isolated);
	ChatStyle(const ChatStyle &other) = delete;
	ChatStyle &operator=(const ChatStyle &other) = delete;
	~ChatStyle();

	void apply(
		not_null<ChatTheme*> theme,
		ChatSurface surface = ChatSurface::Wallpaper,
		Fn<bool()> isClassic = nullptr);
	void applyCustomPalette(const style::palette *palette);
	void applyAdjustedServiceBg(QColor serviceBg);
	void paintReactionBackground(
		QPainter &p,
		QRect rect,
		const QColor &color) const;

	[[nodiscard]] bool dark() const {
		return _dark;
	}
	[[nodiscard]] ChatSurface surface() const {
		return _surface;
	}
	[[nodiscard]] bool grayOutgoing() const {
		return _grayOutgoing;
	}

	[[nodiscard]] std::span<Text::SpecialColor> highlightColors() const;

	[[nodiscard]] rpl::producer<> paletteChanged() const {
		return _paletteChanged.events();
	}
	[[nodiscard]] int paletteVersion() const {
		return _paletteVersion;
	}

	template <typename Type>
	[[nodiscard]] Type value(const Type &original) const {
		auto my = Type();
		// The result belongs to the caller and we know nothing about how
		// long it lives, so its icons must not be tracked for reset.
		_collectOwnedIcons = false;
		const auto guard = gsl::finally([&] { _collectOwnedIcons = true; });
		make(my, original);
		return my;
	}

	template <typename Type>
	[[nodiscard]] const Type &value(
			rpl::lifetime &parentLifetime,
			const Type &original) const {
		const auto my = parentLifetime.make_state<Type>();
		const auto from = _ownedIcons.size();
		make(*my, original);
		if (_ownedIcons.size() != from) {
			// These live in the caller's lifetime, not ours, so they have
			// to leave _ownedIcons when it ends - otherwise the next
			// assignPalette() resets through freed icons.
			auto added = std::vector<not_null<style::icon*>>(
				_ownedIcons.begin() + from,
				_ownedIcons.end());
			parentLifetime.add([
				weak = base::make_weak(this),
				added = std::move(added)
			] {
				if (const auto strong = weak.get()) {
					strong->forgetOwnedIcons(added);
				}
			});
		}
		return *my;
	}

	[[nodiscard]] const CornersPixmaps &serviceBgCornersNormal() const;
	[[nodiscard]] const CornersPixmaps &serviceBgCornersInverted() const;

	[[nodiscard]] const MessageStyle &messageStyle(
		bool outbg,
		bool selected) const;
	[[nodiscard]] const MessageImageStyle &imageStyle(bool selected) const;

	[[nodiscard]] int colorPatternIndex(uint8 colorIndex) const;
	[[nodiscard]] int collectiblePatternIndex(
		const std::shared_ptr<ColorCollectible> &collectible) const;
	[[nodiscard]] ColorIndexValues computeColorIndexValues(
		bool selected,
		uint8 colorIndex) const;

	[[nodiscard]] auto serviceQuoteCache(bool twoColored) const
		-> not_null<Text::QuotePaintCache*>;
	[[nodiscard]] auto serviceReplyCache(bool twoColored) const
		-> not_null<Text::QuotePaintCache*>;
	[[nodiscard]] const ColorIndexValues &coloredValues(
		bool selected,
		uint8 colorIndex) const;
	[[nodiscard]] QColor collectibleNameColor(
		const std::shared_ptr<ColorCollectible> &collectible,
		bool selected) const;
	[[nodiscard]] not_null<Text::QuotePaintCache*> coloredQuoteCache(
		bool selected,
		uint8 colorIndex) const;
	[[nodiscard]] not_null<Text::QuotePaintCache*> coloredReplyCache(
		bool selected,
		uint8 colorIndex) const;
	[[nodiscard]] not_null<Text::QuotePaintCache*> collectibleQuoteCache(
		bool selected,
		const std::shared_ptr<ColorCollectible> &collectible) const;
	[[nodiscard]] not_null<Text::QuotePaintCache*> collectibleReplyCache(
		bool selected,
		const std::shared_ptr<ColorCollectible> &collectible) const;

	[[nodiscard]] const style::TextPalette &coloredTextPalette(
		bool selected,
		uint8 colorIndex) const;
	[[nodiscard]] const style::TextPalette &collectibleTextPalette(
		bool selected,
		const std::shared_ptr<ColorCollectible> &collectible) const;

	[[nodiscard]] not_null<BackgroundEmojiData*> backgroundEmojiData(
		uint64 emojiId,
		const std::shared_ptr<ColorCollectible> &collectible) const;
	[[nodiscard]] not_null<Wallet::CardAngle*> gramCardAngle() const;

	[[nodiscard]] const CornersPixmaps &msgBotKbOverBgAddCornersSmall() const;
	[[nodiscard]] const CornersPixmaps &msgBotKbOverBgAddCornersLarge() const;
	[[nodiscard]] const CornersPixmaps &msgSelectOverlayCorners(
		CachedCornerRadius radius) const;

	[[nodiscard]] const style::TextPalette &historyPsaForwardPalette() const {
		return _historyPsaForwardPalette;
	}
	[[nodiscard]] const style::TextPalette &imgReplyTextPalette() const {
		return _imgReplyTextPalette;
	}
	[[nodiscard]] const style::TextPalette &serviceTextPalette() const {
		return _serviceTextPalette;
	}
	[[nodiscard]] const style::TextPalette &priceTagTextPalette() const {
		return _priceTagTextPalette;
	}
	[[nodiscard]] const style::icon &historyRepliesInvertedIcon() const {
		return _historyRepliesInvertedIcon;
	}
	[[nodiscard]] const style::icon &historyViewsInvertedIcon() const {
		return _historyViewsInvertedIcon;
	}
	[[nodiscard]] const style::icon &historyViewsSendingIcon() const {
		return _historyViewsSendingIcon;
	}
	[[nodiscard]] const style::icon &historyViewsSendingInvertedIcon() const {
		return _historyViewsSendingInvertedIcon;
	}
	[[nodiscard]] const style::icon &historyPinInvertedIcon() const {
		return _historyPinInvertedIcon;
	}
	[[nodiscard]] const style::icon &historySilentInvertedIcon() const {
		return _historySilentInvertedIcon;
	}
	[[nodiscard]] const style::icon &historyEphemeralInvertedIcon() const {
		return _historyEphemeralInvertedIcon;
	}
	[[nodiscard]] const style::icon &historySendingIcon() const {
		return _historySendingIcon;
	}
	[[nodiscard]] const style::icon &historySendingInvertedIcon() const {
		return _historySendingInvertedIcon;
	}
	[[nodiscard]] const style::icon &historySentInvertedIcon() const {
		return _historySentInvertedIcon;
	}
	[[nodiscard]] const style::icon &historyReceivedInvertedIcon() const {
		return _historyReceivedInvertedIcon;
	}
	[[nodiscard]] const style::icon &msgBotKbUrlIcon() const {
		return _msgBotKbUrlIcon;
	}
	[[nodiscard]] const style::icon &msgBotKbPaymentIcon() const {
		return _msgBotKbPaymentIcon;
	}
	[[nodiscard]] const style::icon &msgBotKbSwitchPmIcon() const {
		return _msgBotKbSwitchPmIcon;
	}
	[[nodiscard]] const style::icon &msgBotKbWebviewIcon() const {
		return _msgBotKbWebviewIcon;
	}
	[[nodiscard]] const style::icon &msgBotKbCopyIcon() const {
		return _msgBotKbCopyIcon;
	}
	[[nodiscard]] const style::icon &historyFastCommentsIcon() const {
		return _historyFastCommentsIcon;
	}
	[[nodiscard]] const style::icon &historyFastShareIcon() const {
		return _historyFastShareIcon;
	}
	[[nodiscard]] const style::icon &historyFastTranscribeIcon() const {
		return _historyFastTranscribeIcon;
	}
	[[nodiscard]] const style::icon &historyFastTranscribeLock() const {
		return _historyFastTranscribeLock;
	}
	[[nodiscard]] const style::icon &historyGoToOriginalIcon() const {
		return _historyGoToOriginalIcon;
	}
	[[nodiscard]] const style::icon &historyFastCloseIcon() const {
		return _historyFastCloseIcon;
	}
	[[nodiscard]] const style::icon &historyFastMoreIcon() const {
		return _historyFastMoreIcon;
	}
	[[nodiscard]] const style::icon &historyMapPoint() const {
		return _historyMapPoint;
	}
	[[nodiscard]] const style::icon &historyMapPointInner() const {
		return _historyMapPointInner;
	}
	[[nodiscard]] const style::icon &youtubeIcon() const {
		return _youtubeIcon;
	}
	[[nodiscard]] const style::icon &videoIcon() const {
		return _videoIcon;
	}
	[[nodiscard]] const style::icon &historyPollChoiceRight() const {
		return _historyPollChoiceRight;
	}
	[[nodiscard]] const style::icon &historyPollChoiceWrong() const {
		return _historyPollChoiceWrong;
	}

private:
	using ColoredQuotePaintCaches = std::array<
		std::unique_ptr<Text::QuotePaintCache>,
		kColorIndexCount * 2>;

	struct ColoredPalette {
		ColoredPalette();
		ColoredPalette(const ColoredPalette &other);
		ColoredPalette &operator=(const ColoredPalette &other);

		std::optional<style::owned_color> linkFg;
		style::TextPalette data;
	};

	struct CollectibleColors {
		std::unique_ptr<Text::QuotePaintCache> quote;
		std::unique_ptr<Text::QuotePaintCache> quoteSelected;
		std::unique_ptr<Text::QuotePaintCache> reply;
		std::unique_ptr<Text::QuotePaintCache> replySelected;
		ColoredPalette palette;
		ColoredPalette paletteSelected;
		QColor nameSelected;
	};

	void assignPalette(not_null<const style::palette*> palette);
	void clearColorIndexCaches();
	void updateDarkValue();

	[[nodiscard]] not_null<Text::QuotePaintCache*> coloredCache(
		ColoredQuotePaintCaches &caches,
		bool selected,
		uint8 colorIndex) const;
	[[nodiscard]] not_null<Text::QuotePaintCache*> collectibleCache(
		std::unique_ptr<Text::QuotePaintCache> &cache,
		const std::shared_ptr<ColorCollectible> &collectible,
		bool selected) const;
	[[nodiscard]] CollectibleColors &resolveCollectibleCaches(
		const std::shared_ptr<ColorCollectible> &collectible) const;

	void make(style::color &my, const style::color &original) const;
	void make(style::icon &my, const style::icon &original) const;
	void make(
		style::TextPalette &my,
		const style::TextPalette &original) const;
	void make(
		style::QuoteStyle &my,
		const style::QuoteStyle &original) const;
	void make(
		style::TextStyle &my,
		const style::TextStyle &original) const;
	void make(
		style::FlatLabel &my,
		const style::FlatLabel &original) const;
	void make(style::Check &my, const style::Check &original) const;
	void make(
		style::MarkdownList &my,
		const style::MarkdownList &original) const;
	void make(
		style::MarkdownQuotePaintColors &my,
		const style::MarkdownQuotePaintColors &original) const;
	void make(
		style::MarkdownRule &my,
		const style::MarkdownRule &original) const;
	void make(
		style::MarkdownDisplayMath &my,
		const style::MarkdownDisplayMath &original) const;
	void make(
		style::MarkdownTable &my,
		const style::MarkdownTable &original) const;
	void make(
		style::MarkdownDetails &my,
		const style::MarkdownDetails &original) const;
	void make(
		style::MarkdownEmbedPost &my,
		const style::MarkdownEmbedPost &original) const;
	void make(
		style::MarkdownPlaceholder &my,
		const style::MarkdownPlaceholder &original) const;
	void make(
		style::MarkdownPhoto &my,
		const style::MarkdownPhoto &original) const;
	void make(
		style::MarkdownAudio &my,
		const style::MarkdownAudio &original) const;
	void make(
		style::MarkdownChannelButton &my,
		const style::MarkdownChannelButton &original) const;
	void make(
		style::MarkdownChannel &my,
		const style::MarkdownChannel &original) const;
	void make(
		style::MarkdownRelatedArticle &my,
		const style::MarkdownRelatedArticle &original) const;
	void make(
		style::MarkdownGroupedMedia &my,
		const style::MarkdownGroupedMedia &original) const;
	void make(
		style::MarkdownFailure &my,
		const style::MarkdownFailure &original) const;
	void make(
		style::MarkdownButtonRow &my,
		const style::MarkdownButtonRow &original) const;
	void make(
		style::MarkdownInlineButton &my,
		const style::MarkdownInlineButton &original) const;
	void make(style::Markdown &my, const style::Markdown &original) const;
	void make(
		style::TwoIconButton &my,
		const style::TwoIconButton &original) const;
	void make(
		style::ScrollArea &my,
		const style::ScrollArea &original) const;

	[[nodiscard]] MessageStyle &messageStyleRaw(
		bool outbg,
		bool selected) const;
	[[nodiscard]] MessageStyle &messageIn();
	[[nodiscard]] MessageStyle &messageInSelected();
	[[nodiscard]] MessageStyle &messageOut();
	[[nodiscard]] MessageStyle &messageOutSelected();

	[[nodiscard]] MessageImageStyle &imageStyleRaw(bool selected) const;
	[[nodiscard]] MessageImageStyle &image();
	[[nodiscard]] MessageImageStyle &imageSelected();

	template <typename Type>
	void make(
		Type MessageStyle::*my,
		const Type &originalIn,
		const Type &originalInSelected,
		const Type &originalOut,
		const Type &originalOutSelected);

	template <typename Type>
	void make(
		Type MessageImageStyle::*my,
		const Type &original,
		const Type &originalSelected);

	mutable std::unique_ptr<ReactionBackgroundCache> _reactionBackground;
	mutable CornersPixmaps _serviceBgCornersNormal;
	mutable CornersPixmaps _serviceBgCornersInverted;

	mutable std::array<MessageStyle, 4> _messageStyles;
	mutable std::array<MessageImageStyle, 2> _imageStyles;

	mutable CornersPixmaps _msgBotKbOverBgAddCornersSmall;
	mutable CornersPixmaps _msgBotKbOverBgAddCornersLarge;
	mutable CornersPixmaps _msgSelectOverlayCorners[
		int(CachedCornerRadius::kCount)];

	mutable std::vector<Text::SpecialColor> _highlightColors;
	mutable std::array<
		std::unique_ptr<Text::QuotePaintCache>,
		2> _serviceQuoteCache;
	mutable std::array<
		std::unique_ptr<Text::QuotePaintCache>,
		2> _serviceReplyCache;
	mutable std::array<
		std::optional<ColorIndexValues>,
		2 * kColorIndexCount> _coloredValues;
	mutable ColoredQuotePaintCaches _coloredQuoteCaches;
	mutable ColoredQuotePaintCaches _coloredReplyCaches;
	mutable std::array<
		ColoredPalette,
		2 * kColorIndexCount> _coloredTextPalettes;
	mutable base::flat_map<
		std::weak_ptr<ColorCollectible>,
		CollectibleColors,
		ColorCollectiblePtrCompare> _collectibleCaches;
	mutable base::flat_map<uint64, BackgroundEmojiData> _backgroundEmojis;
	mutable std::unique_ptr<Wallet::CardAngle> _gramCardAngle;

	style::TextPalette _historyPsaForwardPalette;
	style::TextPalette _imgReplyTextPalette;
	style::TextPalette _serviceTextPalette;
	style::TextPalette _priceTagTextPalette;
	style::icon _historyRepliesInvertedIcon = { Qt::Uninitialized };
	style::icon _historyViewsInvertedIcon = { Qt::Uninitialized };
	style::icon _historyViewsSendingIcon = { Qt::Uninitialized };
	style::icon _historyViewsSendingInvertedIcon = { Qt::Uninitialized };
	style::icon _historyPinInvertedIcon = { Qt::Uninitialized };
	style::icon _historySilentInvertedIcon = { Qt::Uninitialized };
	style::icon _historyEphemeralInvertedIcon = { Qt::Uninitialized };
	style::icon _historySendingIcon = { Qt::Uninitialized };
	style::icon _historySendingInvertedIcon = { Qt::Uninitialized };
	style::icon _historySentInvertedIcon = { Qt::Uninitialized };
	style::icon _historyReceivedInvertedIcon = { Qt::Uninitialized };
	style::icon _msgBotKbUrlIcon = { Qt::Uninitialized };
	style::icon _msgBotKbPaymentIcon = { Qt::Uninitialized };
	style::icon _msgBotKbSwitchPmIcon = { Qt::Uninitialized };
	style::icon _msgBotKbWebviewIcon = { Qt::Uninitialized };
	style::icon _msgBotKbCopyIcon = { Qt::Uninitialized };
	style::icon _historyFastCommentsIcon = { Qt::Uninitialized };
	style::icon _historyFastShareIcon = { Qt::Uninitialized };
	style::icon _historyFastMoreIcon = { Qt::Uninitialized };
	style::icon _historyFastTranscribeIcon = { Qt::Uninitialized };
	style::icon _historyFastTranscribeLock = { Qt::Uninitialized };
	style::icon _historyGoToOriginalIcon = { Qt::Uninitialized };
	style::icon _historyFastCloseIcon = { Qt::Uninitialized };
	style::icon _historyMapPoint = { Qt::Uninitialized };
	style::icon _historyMapPointInner = { Qt::Uninitialized };
	style::icon _youtubeIcon = { Qt::Uninitialized };
	style::icon _videoIcon = { Qt::Uninitialized };
	style::icon _historyPollChoiceRight = { Qt::Uninitialized };
	style::icon _historyPollChoiceWrong = { Qt::Uninitialized };

	ColorIndicesCompressed _colorIndices;

	bool _dark = false;
	bool _grayOutgoing = false;
	ChatSurface _surface = ChatSurface::Wallpaper;
	int _paletteVersion = 0;
	Fn<bool()> _isClassic;

	rpl::event_stream<> _paletteChanged;

	rpl::lifetime _defaultPaletteChangeLifetime;
	void forgetOwnedIcons(
		const std::vector<not_null<style::icon*>> &icons) const;

	// Every icon this palette copy owns, collected by make(): they are
	// withPalette() copies of it, so assignPalette() resets exactly these
	// instead of every icon in the process.
	mutable std::vector<not_null<style::icon*>> _ownedIcons;
	mutable bool _collectOwnedIcons = true;

	rpl::lifetime _colorIndicesLifetime;

};

[[nodiscard]] uint8 DecideColorIndex(uint64 id);
[[nodiscard]] uint8 ColorIndexToPaletteIndex(uint8 colorIndex);

[[nodiscard]] QColor FromNameFg(
	not_null<const ChatStyle*> st,
	bool selected,
	uint8 colorIndex,
	const std::shared_ptr<Ui::ColorCollectible> &colorCollectible);

[[nodiscard]] inline QColor FromNameFg(
		const ChatPaintContext &context,
		uint8 colorIndex,
		const std::shared_ptr<Ui::ColorCollectible> &colorCollectible) {
	return context.outbg
		? context.messageStyle()->msgServiceFg->c
		: FromNameFg(
			context.st,
			context.selected(),
			colorIndex,
			colorCollectible);
}

void FillComplexOverlayRect(
	QPainter &p,
	QRect rect,
	const style::color &color,
	const CornersPixmaps &corners);

void FillComplexEllipse(
	QPainter &p,
	not_null<const ChatStyle*> st,
	QRect rect);

} // namespace Ui
