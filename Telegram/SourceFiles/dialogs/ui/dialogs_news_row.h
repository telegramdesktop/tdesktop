/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "data/data_messages.h"
#include "data/data_types.h"
#include "spellcheck/spellcheck_types.h"
#include "ui/userpic_view.h"

class DocumentData;
class History;
class HistoryItem;
class Image;
class PhotoData;
enum class ImageRoundRadius;

namespace Data {
class DocumentMedia;
class PhotoMedia;
class Session;
} // namespace Data

namespace Main {
class Session;
} // namespace Main

namespace Ui {
class ChatStyle;
class RippleAnimation;
class SpoilerAnimation;
} // namespace Ui

namespace Dialogs {
class NewsTranslator;
} // namespace Dialogs

namespace Dialogs::Ui {

using namespace ::Ui;

struct NewsPreviewMedia {
	PhotoData *photo = nullptr;
	DocumentData *document = nullptr;
	FullMsgId origin;
	bool spoiler = false;
	bool duration = false;

	explicit operator bool() const {
		return photo || document;
	}
	friend inline bool operator==(
		const NewsPreviewMedia &,
		const NewsPreviewMedia &) = default;
};

struct NewsRowPaintContext {
	not_null<QImage*> lineCache;
	not_null<const ChatStyle*> chatStyle;
	crl::time now = 0;
	TimeId unixtime = 0;
	int width = 0;
	QRect clip;
	bool selected = false;
	bool paused = false;
	bool separator = false;
};

struct NewsRowMetrics {
	int userpic = 0;
	int header = 0;
	int line = 0;
	int textTop = 0;
	int thumb = 0;

	friend inline bool operator==(NewsRowMetrics, NewsRowMetrics) = default;
};

struct NewsLabelHeader {
	int nameLeft = 0;
	int nameWidth = 0;
	int labelLeft = 0;
	int right = 0;
};

struct NewsTextDirection {
	bool rtl = false;
	bool mixed = false;
};

struct NewsShortLayout {
	int column = 0;
	int height = 0;
	int lines = 0;
	bool preview = false;
	bool overflow = false;
};

struct NewsShortTextContext {
	not_null<QImage*> lineCache;
	crl::time now = 0;
	int width = 0;
	bool paused = false;
};

struct NewsExpandedBody {
	int height = 0;
	bool cut = false;
};

struct NewsExpandedLayout {
	QRect userpic;
	QRect label;
	QRect text;
	QRect more;
	QRect media;
	QRect mediaSlot;
	int height = 0;
};

struct NewsExpandedTextContext {
	not_null<const ChatStyle*> chatStyle;
	crl::time now = 0;
	QRect clip;
	int width = 0;
	uint8 colorIndex = 0;
	bool paused = false;
};

[[nodiscard]] TextWithEntities NewsPreviewText(TextWithEntities text);
[[nodiscard]] TextWithEntities NewsExpandedText(
	not_null<Data::Session*> owner,
	TextWithEntities text);
[[nodiscard]] NewsPreviewMedia FindNewsPreviewMedia(
	const HistoryItemsList &items);
[[nodiscard]] bool NewsItemAvailable(not_null<HistoryItem*> item);
[[nodiscard]] QString FormatNewsTime(
	TimeId date,
	TimeId now,
	TimeId *changes = nullptr);
[[nodiscard]] int NewsRowHeaderHeight();
[[nodiscard]] NewsRowMetrics CountNewsRowMetrics();
[[nodiscard]] NewsLabelHeader CountNewsLabelHeader(
	const NewsRowMetrics &metrics,
	int column,
	int nameMaxWidth,
	int labelWidth,
	bool expanded);
[[nodiscard]] NewsTextDirection SetNewsShortText(
	Text::String &text,
	const TextWithEntities &value,
	Fn<void()> repaint);
void SetNewsExpandedText(
	Text::String &text,
	const TextWithEntities &value,
	not_null<Main::Session*> session,
	Fn<void()> repaint);
[[nodiscard]] NewsShortLayout CountNewsShortLayout(
	const Text::String &text,
	const NewsRowMetrics &metrics,
	int width,
	bool preview);
[[nodiscard]] NewsExpandedLayout CountNewsExpandedLayout(
	const Text::String &text,
	const NewsRowMetrics &metrics,
	int width,
	const NewsPreviewMedia &preview,
	bool label = false,
	bool limit = false,
	std::optional<NewsExpandedBody> natural = std::nullopt);
void PaintNewsShortText(
	QPainter &p,
	const Text::String &text,
	const NewsRowMetrics &metrics,
	const NewsShortLayout &layout,
	NewsTextDirection direction,
	const NewsShortTextContext &context);
void PaintNewsExpandedText(
	QPainter &p,
	const Text::String &text,
	QRect rect,
	const NewsExpandedTextContext &context);
void PaintNewsShortPreview(
	QPainter &p,
	const NewsRowMetrics &metrics,
	int outerWidth,
	QImage image,
	DocumentData *video);
[[nodiscard]] bool PaintNewsExpandedPreview(
	QPainter &p,
	const NewsPreviewMedia &preview,
	std::shared_ptr<Data::PhotoMedia> &photoMedia,
	std::shared_ptr<Data::DocumentMedia> &documentMedia,
	const NewsExpandedLayout &layout,
	const NewsRowMetrics &metrics,
	int outerWidth,
	QRect clip);
void PaintNewsSeparator(QPainter &p, int left, int height, int outerWidth);

class NewsRow final {
public:
	NewsRow(not_null<HistoryItem*> item, Fn<void()> repaint);
	~NewsRow();

	[[nodiscard]] not_null<History*> history() const;
	[[nodiscard]] MessageGroupId groupId() const;
	[[nodiscard]] const HistoryItemsList &items() const;
	[[nodiscard]] not_null<HistoryItem*> openItem() const;
	[[nodiscard]] Data::MessagePosition position() const;
	[[nodiscard]] bool empty() const;
	[[nodiscard]] LanguageId translatedFrom() const;

	void addItem(not_null<HistoryItem*> item);
	void removeItem(not_null<const HistoryItem*> item);
	void invalidate();
	void invalidateTime();
	void revokeRestricted(not_null<const HistoryItem*> refreshed);

	int resizeGetHeight(int width, bool expanded, NewsTranslator *translator);
	[[nodiscard]] int height() const;
	[[nodiscard]] int top() const;
	void setTop(int top);
	void setCoverHeight(int height);
	void uncover();
	[[nodiscard]] bool covered() const;

	[[nodiscard]] TimeId timeChanges(TimeId now) const;

	void paint(QPainter &p, const NewsRowPaintContext &context);
	[[nodiscard]] bool revealsAt(QPoint point, int outerWidth) const;
	void reveal();
	void addRipple(QPoint origin, QSize size, Fn<void()> updateCallback);
	void stopLastRipple();
	void unloadHeavyPart();

private:
	struct Header {
		int nameLeft = 0;
		int nameWidth = 0;
		int labelLeft = 0;
		int viewsLeft = 0;
		int timeLeft = 0;
		int right = 0;
	};

	void prepare(NewsTranslator *translator);
	void validateTime(TimeId now) const;
	[[nodiscard]] Header countHeader(TimeId now) const;
	[[nodiscard]] NewsExpandedLayout expandedLayout() const;

	void paintUserpic(QPainter &p, QRect rect, int outerWidth);
	void paintHeader(QPainter &p, const NewsRowPaintContext &context);
	void paintTranslation(
		QPainter &p,
		QRect band,
		const style::color &fg,
		int outerWidth) const;
	void paintText(QPainter &p, const NewsRowPaintContext &context);
	void paintExpandedText(
		QPainter &p,
		const NewsRowPaintContext &context,
		const NewsExpandedLayout &layout);
	[[nodiscard]] bool paintPreview(
		QPainter &p,
		const NewsRowPaintContext &context,
		QRect media,
		QRect badge,
		ImageRoundRadius radius);
	void paintDuration(QPainter &p, QRect thumb, int outerWidth) const;
	void validateSpoilerThumbnail(not_null<const Image*> image, QSize size);
	void validateLoading(bool loading);

	const not_null<History*> _history;
	const MessageGroupId _groupId;
	HistoryItemsList _items;
	HistoryItemsList _restricted;
	Fn<void()> _repaint;
	NewsPreviewMedia _preview;
	Text::String _text;
	std::shared_ptr<Data::PhotoMedia> _photoMedia;
	std::shared_ptr<Data::DocumentMedia> _documentMedia;
	std::unique_ptr<SpoilerAnimation> _spoiler;
	std::unique_ptr<RippleAnimation> _ripple;
	PeerUserpicView _userpic;
	QImage _spoilerThumbnail;
	qint64 _spoilerThumbnailKey = 0;
	QImage _cornersCache;
	rpl::lifetime _loading;
	NewsRowMetrics _metrics;
	LanguageId _translatedFrom;
	QString _viewsText;
	QString _translationText;
	mutable QString _timeText;
	mutable TimeId _timeChanges = 0;
	mutable int _timeWidth = 0;
	int _viewsWidth = 0;
	int _translationWidth = 0;
	int _layoutWidth = 0;
	int _column = 0;
	int _textHeight = 0;
	int _mediaHeight = 0;
	int _height = 0;
	int _top = 0;
	uint32 _lines : 2 = 0;
	uint32 _prepared : 1 = 0;
	uint32 _overflow : 1 = 0;
	uint32 _textRtl : 1 = 0;
	uint32 _textMixed : 1 = 0;
	uint32 _covered : 1 = 0;
	uint32 _expanded : 1 = 0;
	uint32 _translating : 1 = 0;
	uint32 _revealed : 1 = 0;

};

} // namespace Dialogs::Ui
