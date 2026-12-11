/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/runtime_composer.h"
#include "history/view/media/history_view_file.h"

class QPainter;

namespace style {
struct HistoryFileLayout;
} // namespace style

struct HistoryDocumentNamed;
struct HistoryDocumentThumbed;
class HistoryDocumentVoice;

namespace Data {
class DocumentMedia;
} // namespace Data

namespace Ui::Text {
class String;
} // namespace Ui::Text

namespace HistoryView {

using TtlPaintCallback = Fn<void(QPainter&, QRect, QColor)>;

class Document final
	: public File
	, public RuntimeComposer<Document> {
public:
	Document(
		not_null<Element*> parent,
		not_null<HistoryItem*> realParent,
		not_null<DocumentData*> document);
	~Document();

	void hideCornerDownload() {
		_hideCornerDownload = true;
	}

	bool hideMessageText() const override {
		return false;
	}

	void draw(QPainter &p, const PaintContext &context) const override;
	TextState textState(QPoint point, StateRequest request) const override;
	void updatePressed(QPoint point) override;

	[[nodiscard]] TextSelection adjustSelection(
		TextSelection selection,
		TextSelectType type) const override;
	uint16 fullSelectionLength() const override;
	bool hasTextForCopy() const override;

	TextForMimeData selectedText(TextSelection selection) const override;
	SelectedQuote selectedQuote(TextSelection selection) const override;
	TextSelection selectionFromQuote(
		const SelectedQuote &quote) const override;

	bool uploading() const override;

	DocumentData *getDocument() const override {
		return _data;
	}

	void hideSpoilers() override;
	bool needsBubble() const override {
		return true;
	}
	bool customInfoLayout() const override {
		return false;
	}
	QMargins bubbleMargins() const override;
	int bubbleWidthLimit() const override;

	QMargins paddingForGrouping() const override;
	QSize sizeForGroupingOptimal(int maxWidth, bool last) const override;
	QSize sizeForGrouping(int width) const override;
	int widenGroupingMaxWidth(int current, bool last) override;
	int contributedMaxMonospaceWidth() const override;
	void drawGrouped(
		QPainter &p,
		const PaintContext &context,
		const QRect &geometry,
		RectParts sides,
		Ui::BubbleRounding rounding,
		float64 highlightOpacity,
		not_null<uint64*> cacheKey,
		not_null<QPixmap*> cache) const override;
	TextState getStateGrouped(
		const QRect &geometry,
		RectParts sides,
		QPoint point,
		StateRequest request) const override;

	bool voiceProgressAnimationCallback(crl::time now);

	void clickHandlerActiveChanged(const ClickHandlerPtr &p, bool active) override;
	void clickHandlerPressedChanged(const ClickHandlerPtr &p, bool pressed) override;

	void refreshParentId(not_null<HistoryItem*> realParent) override;
	void parentTextUpdated() override;

	bool hasHeavyPart() const override;
	void unloadHeavyPart() override;

protected:
	float64 dataProgress() const override;
	bool dataFinished() const override;
	bool dataLoaded() const override;

private:
	struct TranscribeHighlight;

	enum class LayoutMode {
		Full,
		Grouped,
	};

	[[nodiscard]] const style::HistoryFileLayout &fileLayout(
		bool thumbed,
		LayoutMode mode = LayoutMode::Full) const;
	[[nodiscard]] int countTopMinus() const;
	[[nodiscard]] int transcribeSkip() const;
	[[nodiscard]] int controlsWidth(int width) const;

	void draw(
		QPainter &p,
		const PaintContext &context,
		int width,
		LayoutMode mode,
		Ui::BubbleRounding outsideRounding) const;
	[[nodiscard]] TextState textState(
		QPoint point,
		QSize layout,
		StateRequest request,
		LayoutMode mode) const;
	void ensureDataMediaCreated() const;

	[[nodiscard]] Ui::Text::String createCaption() const;

	QSize countOptimalSize() override;
	QSize countCurrentSize(int newWidth) override;

	void refreshCaption(bool last);
	void createComponents();
	void fillNamedFromData(not_null<HistoryDocumentNamed*> named);

	[[nodiscard]] Ui::BubbleRounding thumbRounding(
		LayoutMode mode,
		Ui::BubbleRounding outsideRounding) const;
	void validateThumbnail(
		not_null<const HistoryDocumentThumbed*> thumbed,
		int size,
		Ui::BubbleRounding rounding) const;

	void setStatusSize(int64 newSize, TimeId realDuration = 0) const;
	bool updateStatusText(
		std::optional<int> *voicePositionMs = nullptr) const; // returns showPause
	void paintTranscribed(
		QPainter &p,
		const PaintContext &context,
		QPoint position,
		int availableWidth,
		std::optional<int> positionMs,
		TextSelection selection) const;
	[[nodiscard]] bool validateTranscribeHighlight(
		std::optional<int> positionMs,
		int availableWidth,
		float64 ratio) const;
	void validateTranscribeLayout(
		not_null<const HistoryDocumentVoice*> voice,
		int captionw) const;
	void validateTranscribeExcerpt(
		not_null<const HistoryDocumentVoice*> voice,
		int captionw) const;
	[[nodiscard]] QRect transcribeShowMoreRect(
		not_null<const HistoryDocumentVoice*> voice,
		int top) const;
	[[nodiscard]] int thumbedLinkMaxWidth() const;

	[[nodiscard]] bool downloadInCorner() const;
	void drawCornerDownload(
		QPainter &p,
		const PaintContext &context,
		LayoutMode mode) const;
	void paintPlaybackBlobs(
		QPainter &p,
		const PaintContext &context,
		QRect inner) const;
	[[nodiscard]] TextState cornerDownloadTextState(
		QPoint point,
		StateRequest request,
		LayoutMode mode) const;

	not_null<DocumentData*> _data;
	mutable std::shared_ptr<Data::DocumentMedia> _dataMedia;
	mutable QImage _iconCache;
	mutable QImage _cornerDownloadCache;

	class TooltipFilename {
	public:
		void setElided(bool value);
		void setMoused(bool value);
		void setTooltipText(QString text);
		void updateTooltipForLink(ClickHandler *link);
		void updateTooltipForState(TextState &state) const;
	private:
		ClickHandler *_lastLink = nullptr;
		bool _elided = false;
		bool _moused = false;
		bool _stale = false;
		QString _tooltip;
	};

	mutable TooltipFilename _tooltipFilename;

	TtlPaintCallback _drawTtl;
	mutable std::unique_ptr<TranscribeHighlight> _transcribeHighlight;

	mutable float64 _voiceHoverProgress = -1;

	bool _hideCornerDownload = false;
	bool _transcribedRound = false;

};

bool DrawThumbnailAsSongCover(
	QPainter &p,
	const style::color &colored,
	const std::shared_ptr<Data::DocumentMedia> &dataMedia,
	const QRect &rect,
	const style::color *selectionOverlay = nullptr);

[[nodiscard]] const style::HistoryFileLayout &DocumentFileLayout(
	not_null<const Element*> view,
	bool thumbed);

rpl::producer<> TTLVoiceStops(FullMsgId fullId);

} // namespace HistoryView
