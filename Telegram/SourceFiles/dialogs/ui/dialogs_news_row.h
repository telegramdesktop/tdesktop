/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "data/data_messages.h"
#include "data/data_types.h"
#include "ui/userpic_view.h"

class DocumentData;
class History;
class HistoryItem;
class Image;
class PhotoData;

namespace Data {
class DocumentMedia;
class PhotoMedia;
} // namespace Data

namespace Ui {
class RippleAnimation;
class SpoilerAnimation;
} // namespace Ui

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
	crl::time now = 0;
	TimeId unixtime = 0;
	int width = 0;
	bool selected = false;
	bool paused = false;
	bool separator = false;
};

[[nodiscard]] TextWithEntities NewsPreviewText(TextWithEntities text);
[[nodiscard]] NewsPreviewMedia FindNewsPreviewMedia(
	const HistoryItemsList &items);
[[nodiscard]] QString FormatNewsTime(
	TimeId date,
	TimeId now,
	TimeId *changes = nullptr);
[[nodiscard]] int NewsRowHeaderHeight();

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

	void addItem(not_null<HistoryItem*> item);
	void removeItem(not_null<const HistoryItem*> item);
	void invalidate();
	void invalidateTime();
	void revokeRestricted();

	int resizeGetHeight(int width);
	[[nodiscard]] int height() const;
	[[nodiscard]] int fullHeight() const;
	void setFullHeight(int height);
	[[nodiscard]] int top() const;
	void setTop(int top);
	void setCoverHeight(int height);
	void uncover();
	[[nodiscard]] bool covered() const;

	[[nodiscard]] TimeId timeChanges(TimeId now) const;

	void paint(QPainter &p, const NewsRowPaintContext &context);
	void addRipple(QPoint origin, QSize size, Fn<void()> updateCallback);
	void stopLastRipple();
	void unloadHeavyPart();

private:
	struct Metrics {
		int userpic = 0;
		int header = 0;
		int line = 0;
		int textTop = 0;
		int thumb = 0;

		friend inline bool operator==(Metrics, Metrics) = default;
	};
	struct Header {
		int nameLeft = 0;
		int nameWidth = 0;
		int timeLeft = 0;
		int right = 0;
	};

	[[nodiscard]] static Metrics CountMetrics();

	void prepare();
	void validateTime(TimeId now) const;
	[[nodiscard]] Header countHeader(TimeId now) const;

	void paintHeader(QPainter &p, const NewsRowPaintContext &context);
	void paintText(QPainter &p, const NewsRowPaintContext &context);
	[[nodiscard]] bool paintPreview(
		QPainter &p,
		const NewsRowPaintContext &context);
	void paintDuration(QPainter &p, QRect thumb, int outerWidth) const;
	void validateSpoilerThumbnail(not_null<const Image*> image);
	void validatePreviewMedia();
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
	Metrics _metrics;
	mutable QString _timeText;
	mutable TimeId _timeChanges = 0;
	mutable int _timeWidth = 0;
	int _layoutWidth = 0;
	int _column = 0;
	int _height = 0;
	int _fullHeight = -1;
	int _top = 0;
	uint32 _lines : 2 = 0;
	uint32 _prepared : 1 = 0;
	uint32 _overflow : 1 = 0;
	uint32 _textRtl : 1 = 0;
	uint32 _textMixed : 1 = 0;
	uint32 _covered : 1 = 0;

};

} // namespace Dialogs::Ui
