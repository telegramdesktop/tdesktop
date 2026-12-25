/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/timer.h"
#include "base/unique_qptr.h"
#include "base/weak_ptr.h"
#include "editor/video/video_editor_common.h"
#include "ui/effects/animations.h"
#include "ui/rp_widget.h"

namespace Ui {
class IconButton;
class ImportantTooltip;
class LayerWidget;
class RippleButton;
class FlatLabel;
} // namespace Ui

namespace Editor {

class CaptionBar;
class Crop;
class SegmentPlayer;
class TimelineSeeker;
class VideoTimeline;
class VideoQualitySlider;

struct VideoEditorDescriptor {
	QString path;
	QByteArray content;
	QImage preview;
	QSize dimensions;
	crl::time duration = 0;
	VideoEditorData data;

	VideoModifications initial;
};

class VideoEditor final
	: public Ui::RpWidget
	, public base::has_weak_ptr {
public:
	VideoEditor(
		not_null<QWidget*> parent,
		VideoEditorDescriptor descriptor);
	~VideoEditor();

	void startPlayback();

	[[nodiscard]] rpl::producer<VideoModifications> doneRequests() const {
		return _done.events();
	}
	[[nodiscard]] rpl::producer<> cancelRequests() const {
		return _cancel.events();
	}

	[[nodiscard]] VideoModifications collect() const;

	[[nodiscard]] TextWithTags caption() const;
	[[nodiscard]] int period() const;
	[[nodiscard]] bool edited() const;

private:
	enum class GifState {
		Pending,
		Allowed,
		TooLarge,
		Unavailable,
	};

	void setupStreaming();
	void setupControls();
	void confirm();
	void setupGifButton();
	void refreshGifButton();
	void showGifTooltip();
	void hideGifTooltip();
	void setupTimeline();
	void setupQuality();
	void setupSizeEstimate();
	void refreshSizeEstimate();
	void refreshQualityLevels();
	void setupTapToPause();
	void updateBubble();
	void startCapture();
	[[nodiscard]] QRect captureFrom() const;
	[[nodiscard]] QSize bubbleSize() const;
	void refreshCoverPreview();
	void invalidateCoverPreview();
	void togglePause();
	void paintPlayBadge(QPainter &p);
	void paintCanvas(QPainter &p);
	void applyGeometry();
	void paint(QPainter &p);
	void keyPressEvent(QKeyEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *e) override;
	void wheelEvent(QWheelEvent *e) override;
	bool eventHook(QEvent *e) override;

	void layoutCanvas(QRect contentRect);
	[[nodiscard]] QRectF canvasMediaRect() const;
	[[nodiscard]] QRectF canvasBasePlacement() const;
	[[nodiscard]] float64 canvasScale() const;
	[[nodiscard]] QSize frameRequestSize() const;
	void clampCanvasShift();
	void restoreCanvasPlacement(QRect rect);
	void zoomCanvas(float64 factor, QPoint about);
	void canvasChanged();

	const QString _path;
	const QByteArray _content;
	const QImage _preview;
	const QSize _dimensions;
	const crl::time _duration = 0;
	const VideoEditorData _data;

	const VideoModifications _initial;

	Media::Encode::SourceInfo _source;

	PhotoModifications _geometry;
	crl::time _from = 0;
	crl::time _till = 0;
	crl::time _cover = 0;
	bool _gif = false;
	GifState _gifState = GifState::Pending;

	std::unique_ptr<SegmentPlayer> _player;
	base::unique_qptr<Crop> _crop;
	base::unique_qptr<VideoTimeline> _timeline;
	std::unique_ptr<TimelineSeeker> _seeker;
	base::unique_qptr<VideoQualitySlider> _quality;
	base::unique_qptr<Ui::RpWidget> _controls;
	base::unique_qptr<CaptionBar> _captionBar;
	base::unique_qptr<Ui::RpWidget> _bar;
	base::unique_qptr<Ui::IconButton> _rotate;
	base::unique_qptr<Ui::IconButton> _flip;
	base::unique_qptr<Ui::IconButton> _gifButton;
	base::unique_qptr<Ui::ImportantTooltip> _gifTooltip;
	base::unique_qptr<Ui::RippleButton> _confirm;
	base::unique_qptr<Ui::RippleButton> _cancelButton;
	base::unique_qptr<Ui::FlatLabel> _about;
	base::unique_qptr<Ui::FlatLabel> _hint;
	base::unique_qptr<Ui::RpWidget> _bubble;
	base::unique_qptr<Ui::RpWidget> _capture;
	Ui::Animations::Simple _captureShown;
	QImage _bubblePreview;

	QRect _frameRect;
	QTransform _frameMatrix;
	QRect _innerRect;
	QRect _contentRect;
	QRect _canvasRect;
	QRect _mediaRect;
	float64 _canvasZoom = 1.;
	QPointF _canvasShift;
	std::optional<QRect> _canvasRestored;
	QPointF _canvasDragShift;
	std::optional<QPoint> _canvasPress;
	bool _canvasMoved = false;
	bool _dragging = false;
	bool _userPaused = false;
	crl::time _bubbleCover = -1;
	bool _bubbleBusy = false;
	bool _bubbleVisible = false;
	bool _draggingHead = false;
	crl::time _bubbleShownAt = 0;
	base::Timer _bubbleHideTimer;
	Ui::Animations::Simple _bubbleShown;

	rpl::event_stream<VideoModifications> _done;
	rpl::event_stream<> _cancel;

};

void InitVideoEditorLayer(
	not_null<Ui::LayerWidget*> layer,
	not_null<VideoEditor*> editor,
	Fn<void(VideoModifications)> doneCallback);

} // namespace Editor
