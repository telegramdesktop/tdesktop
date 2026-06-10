/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include <any>

class QPainter;
class Image;
class HistoryItem;
class SecretChatData;
enum class ImageRoundRadius;

namespace style {
struct DialogRow;
struct DialogsMiniIcon;
} // namespace style

namespace Ui {
class SpoilerAnimation;
} // namespace Ui

namespace Data {
class Forum;
class SavedMessages;
} // namespace Data

namespace HistoryView {
struct ToPreviewOptions;
struct ItemPreviewImage;
struct ItemPreview;
} // namespace HistoryView

namespace Dialogs::Ui {

using namespace ::Ui;

struct PaintContext;
struct TopicJumpCache;
class TopicsView;

[[nodiscard]] TextWithEntities DialogsPreviewText(TextWithEntities text);

class MessageView final {
public:
	MessageView();
	~MessageView();

	using ToPreviewOptions = HistoryView::ToPreviewOptions;
	using ItemPreviewImage = HistoryView::ItemPreviewImage;
	using ItemPreview = HistoryView::ItemPreview;

	void itemInvalidated(not_null<const HistoryItem*> item);
	[[nodiscard]] bool dependsOn(not_null<const HistoryItem*> item) const;

	[[nodiscard]] bool prepared(
		not_null<const HistoryItem*> item,
		Data::Forum *forum,
		Data::SavedMessages *monoforum) const;
	void prepare(
		not_null<const HistoryItem*> item,
		Data::Forum *forum,
		Data::SavedMessages *monoforum,
		Fn<void()> customEmojiRepaint,
		ToPreviewOptions options);

	void prepare(
		not_null<const SecretChatData*> secretChat,
		Fn<void()> customEmojiRepaint);

	void paint(
		QPainter &p,
		const QRect &geometry,
		const PaintContext &context) const;

	[[nodiscard]] bool hasAnimatedContent() const;
	[[nodiscard]] QRect lastPaintGeometry() const {
		return _lastPaintGeometry;
	}
	void resetLastPaintGeometry();

	[[nodiscard]] bool isInTopicJump(int x, int y) const;
	void addTopicJumpRipple(
		QPoint origin,
		not_null<TopicJumpCache*> topicJumpCache,
		Fn<void()> updateCallback);
	void stopLastRipple();
	void clearRipple();

private:
	struct LoadingContext;

	[[nodiscard]] int countWidth() const;
	void paintJumpToLast(
		QPainter &p,
		const QRect &rect,
		const PaintContext &context,
		int width1) const;

	mutable const HistoryItem *_textCachedFor = nullptr;
	mutable int _secretChatStateCached = -1;
	mutable int _secretChatNameVersionCached = -1;
	mutable Text::String _senderCache;
	mutable std::unique_ptr<TopicsView> _topics;
	mutable Text::String _textCache;
	mutable std::vector<ItemPreviewImage> _imagesCache;
	mutable std::unique_ptr<SpoilerAnimation> _spoiler;
	mutable std::unique_ptr<LoadingContext> _loadingContext;
	mutable const style::DialogsMiniIcon *_leftIcon = nullptr;
	mutable QImage _cornersCache;
	mutable QRect _lastPaintGeometry;
	mutable bool _hasPlainLinkAtBegin = false;
	mutable bool _unreadMedia = false;
	mutable bool _quoteTargetMissing = false;

};

[[nodiscard]] HistoryView::ItemPreview PreviewWithSender(
	HistoryView::ItemPreview &&preview,
	const QString &sender,
	TextWithEntities topic);

} // namespace Dialogs::Ui
