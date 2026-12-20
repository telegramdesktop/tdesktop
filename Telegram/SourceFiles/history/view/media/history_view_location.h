/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "data/data_location.h"
#include "history/view/media/history_view_media.h"

class QPainter;

namespace Data {
class CloudImage;
} // namespace Data

namespace Ui {
class BoxShadow;
class DynamicImage;
} // namespace Ui

namespace HistoryView {

class LocationPlaceholder;

class Location : public Media {
public:
	Location(
		not_null<Element*> parent,
		std::shared_ptr<Data::CloudImage> data,
		Data::LocationPoint point,
		Element *replacing = nullptr,
		TimeId livePeriod = 0,
		QSize sizeOverride = QSize());
	Location(
		not_null<Element*> parent,
		std::shared_ptr<Data::CloudImage> data,
		Data::LocationPoint point,
		const QString &title,
		const QString &description);
	~Location();

	void draw(QPainter &p, const PaintContext &context) const override;
	TextState textState(QPoint point, StateRequest request) const override;
	void clickHandlerPressedChanged(
		const ClickHandlerPtr &handler,
		bool pressed) override;

	[[nodiscard]] TextSelection adjustSelection(
		TextSelection selection,
		TextSelectType type) const override;
	uint16 fullSelectionLength() const override {
		return _title.length() + _description.length();
	}
	bool hasTextForCopy() const override {
		return !_title.isEmpty() || !_description.isEmpty();
	}

	bool toggleSelectionByHandlerClick(const ClickHandlerPtr &p) const override {
		return p == _link;
	}
	bool dragItemByHandler(const ClickHandlerPtr &p) const override {
		return p == _link;
	}

	TextForMimeData selectedText(TextSelection selection) const override;

	bool hideMessageText() const override;
	bool needsBubble() const override;
	bool customInfoLayout() const override {
		return _live || (_title.isEmpty() && _description.isEmpty());
	}
	QPoint resolveCustomInfoRightBottom() const override;

	bool skipBubbleTail() const override {
		return _title.isEmpty()
			&& _description.isEmpty()
			&& isRoundedInBubbleBottom();
	}

	QImage locationTakeImage() override;

	void unloadHeavyPart() override;
	bool hasHeavyPart() const override;

private:
	struct Live;
	[[nodiscard]] static std::unique_ptr<Live> CreateLiveTracker(
		not_null<Element*> parent,
		TimeId period);

	void ensureMediaCreated() const;
	void ensureUserpicCreated() const;

	void validateImageCache(
		QSize outer,
		Ui::BubbleRounding rounding) const;
	void validateImageCache(
		const QImage &source,
		QImage &cache,
		Ui::BubbleRounding &cacheRounding,
		QSize outer,
		Ui::BubbleRounding rounding) const;

	void paintLiveRemaining(
		QPainter &p,
		const PaintContext &context,
		QRect bottom) const;

	QSize countOptimalSize() override;
	QSize countCurrentSize(int newWidth) override;

	[[nodiscard]] TextSelection toDescriptionSelection(
		TextSelection selection) const;
	[[nodiscard]] TextSelection fromDescriptionSelection(
		TextSelection selection) const;

	[[nodiscard]] int fullWidth() const;
	[[nodiscard]] int fullHeight() const;

	void checkLiveCrossfadeStart() const;
	void updateLiveStatus();
	void checkLiveFinish();

	const std::shared_ptr<Data::CloudImage> _data;
	mutable std::unique_ptr<Live> _live;
	mutable std::shared_ptr<QImage> _media;
	mutable std::shared_ptr<Ui::DynamicImage> _userpic;
	mutable std::unique_ptr<Ui::BoxShadow> _pinShadow;
	Ui::Text::String _title, _description;
	ClickHandlerPtr _link;
	QSize _sizeOverride;
	bool _liveLocation = false;

	int _thumbnailHeight = 0;
	mutable QImage _imageCache;
	mutable Ui::BubbleRounding _imageCacheRounding;
	std::unique_ptr<LocationPlaceholder> _placeholder;
	mutable QPoint _lastPoint;
	rpl::lifetime _previewLifetime;

};

} // namespace HistoryView
