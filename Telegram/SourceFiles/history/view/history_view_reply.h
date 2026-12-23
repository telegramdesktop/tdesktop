/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "history/view/history_view_element.h"

class QPainter;

namespace Data {
class Session;
} // namespace Data

namespace Ui {
struct SpoilerMessFrame;
class SpoilerAnimation;
struct BackgroundEmojiData;
struct BackgroundEmojiCache;
struct ColorCollectible;
} // namespace Ui

namespace Ui::Text {
class CustomEmoji;
struct QuotePaintCache;
} // namespace Ui::Text

namespace HistoryView {

void ValidateBackgroundEmoji(
	DocumentId backgroundEmojiId,
	const std::shared_ptr<Ui::ColorCollectible> &collectible,
	not_null<Ui::BackgroundEmojiData*> data,
	not_null<Ui::BackgroundEmojiCache*> cache,
	not_null<Ui::Text::QuotePaintCache*> quote,
	not_null<const Element*> view);

// For this one data->firstFrameMask or data->emoji must be already set.
void ValidateBackgroundEmoji(
	not_null<Ui::BackgroundEmojiData*> data,
	not_null<Ui::BackgroundEmojiCache*> cache,
	not_null<Ui::Text::QuotePaintCache*> quote);
[[nodiscard]] auto CreateBackgroundEmojiInstance(
	not_null<Data::Session*> owner,
	DocumentId backgroundEmojiId,
	Fn<void()> repaint)
-> std::unique_ptr<Ui::Text::CustomEmoji>;
[[nodiscard]] auto CreateBackgroundGiftInstance(
	not_null<Data::Session*> owner,
	DocumentId giftEmojiId,
	Fn<void()> repaint)
-> std::unique_ptr<Ui::Text::CustomEmoji>;

void FillBackgroundEmoji(
	QPainter &p,
	const QRect &rect,
	bool quote,
	const Ui::BackgroundEmojiCache &cache,
	const QImage &firstGiftFrame);

void FillPreviewSpoiler(
	QPainter &p,
	QRect rect,
	const QPixmap &preview,
	const Ui::SpoilerMessFrame &frame,
	QImage &cache);

class Reply final : public RuntimeComponent<Reply, Element> {
public:
	struct PlainLayout;

	Reply();
	Reply(const Reply &other) = delete;
	Reply(Reply &&other) = delete;
	Reply &operator=(const Reply &other) = delete;
	Reply &operator=(Reply &&other);
	~Reply();

	void update(
		not_null<Element*> view,
		not_null<HistoryMessageReply*> data);

	[[nodiscard]] bool isNameUpdated(
		not_null<const Element*> view,
		not_null<HistoryMessageReply*> data) const;
	void updateName(
		not_null<const Element*> view,
		not_null<HistoryMessageReply*> data,
		std::optional<PeerData*> resolvedSender = std::nullopt) const;
	[[nodiscard]] int resizeToWidth(int width) const;
	[[nodiscard]] int height() const;
	[[nodiscard]] QMargins margins() const;

	bool expand();

	void paint(
		QPainter &p,
		not_null<const Element*> view,
		const Ui::ChatPaintContext &context,
		int x,
		int y,
		int w,
		bool inBubble) const;
	void unloadPersistentAnimation();

	[[nodiscard]] PlainLayout layoutPlain(
		int top,
		int column,
		int iconSkip,
		int secondLimit) const;
	void paintPlain(
		QPainter &p,
		not_null<const Element*> view,
		const Ui::ChatPaintContext &context,
		QPoint origin,
		const PlainLayout &layout,
		bool pressed) const;

	void createRippleAnimation(
		not_null<const Element*> view,
		QSize size) const;
	void saveRipplePoint(QPoint point) const;
	void addRipple();
	void stopLastRipple();

	[[nodiscard]] int maxWidth() const {
		return _maxWidth;
	}
	[[nodiscard]] ClickHandlerPtr link() const {
		return _link;
	}

	[[nodiscard]] static TextWithEntities PeerEmoji(PeerData *peer);
	[[nodiscard]] static TextWithEntities ComposePreviewName(
		not_null<History*> history,
		not_null<HistoryItem*> to,
		const FullReplyTo &replyTo);
	[[nodiscard]] static const TextWithEntities &ComposePreviewQuote(
		const FullReplyTo &replyTo);

private:
	[[nodiscard]] bool hasBackgroundEmoji() const;
	[[nodiscard]] int nameIconsSkip() const;
	[[nodiscard]] int previewSkip() const;
	[[nodiscard]] Ui::Text::GeometryDescriptor textGeometry(
		int available,
		int firstLineSkip,
		bool *outElided = nullptr) const;
	[[nodiscard]] QSize countMultilineOptimalSize(
		int firstLineSkip) const;
	void setLinkFrom(
		not_null<Element*> view,
		not_null<HistoryMessageReply*> data);
	void updatePlain(
		not_null<Element*> view,
		not_null<HistoryMessageReply*> data,
		const TextWithEntities &text,
		const Ui::Text::MarkedContext &context);
	void updatePlainAuthor(
		not_null<Element*> view,
		not_null<HistoryMessageReply*> data);
	void paintPreview(
		QPainter &p,
		not_null<const Element*> view,
		const Ui::ChatPaintContext &context,
		QRect to) const;

	[[nodiscard]] PeerData *sender(
		not_null<const Element*> view,
		not_null<HistoryMessageReply*> data) const;
	[[nodiscard]] QString senderName(
		not_null<const Element*> view,
		not_null<HistoryMessageReply*> data,
		bool shorten) const;
	[[nodiscard]] QString senderName(
		not_null<PeerData*> peer,
		bool shorten) const;

	ClickHandlerPtr _link;
	std::unique_ptr<Ui::SpoilerAnimation> _spoiler;
	mutable QImage _spoilerCache;
	mutable PeerData *_externalSender = nullptr;
	mutable PeerData *_colorPeer = nullptr;
	mutable struct {
		std::unique_ptr<Ui::RippleAnimation> animation;
		QPoint lastPoint;
		QPoint lastPaintedPoint;
	} _ripple;
	mutable Ui::Text::String _name;
	mutable Ui::Text::String _text;
	mutable QString _stateText;
	mutable int _maxWidth = 0;
	mutable int _minHeight = 0;
	mutable int _height = 0;
	mutable int _nameVersion = 0;
	uint8 _hiddenSenderColorIndexPlusOne : 7 = 0;
	uint8 _hasQuoteIcon : 1 = 0;
	uint8 _hasBackgroundEmoji : 1 = 0;
	uint8 _expanded : 1 = 0;
	mutable uint8 _expandable : 1 = 0;
	mutable uint8 _minHeightExpandable : 1 = 0;
	mutable uint8 _nameTwoLines : 1 = 0;
	mutable uint8 _hasPreview : 1 = 0;
	mutable uint8 _previewHidden : 1 = 0;
	mutable uint8 _displaying : 1 = 0;
	mutable uint8 _multiline : 1 = 0;
	uint8 _plainIcon : 1 = 0;

};

} // namespace HistoryView
