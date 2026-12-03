/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "ui/chat/attach/attach_abstract_single_media_preview.h"

#include "editor/photo_editor_common.h"
#include "ui/chat/attach/attach_controls.h"
#include "ui/chat/attach/attach_prepare.h"
#include "ui/effects/spoiler_mess.h"
#include "ui/image/image_prepare.h"
#include "ui/painter.h"
#include "ui/power_saving.h"
#include "ui/ui_utility.h"

#include "styles/style_boxes.h"
#include "styles/style_chat.h"
#include "styles/style_chat_helpers.h"
#include "styles/style_chat_style.h"
#include "styles/style_layers.h"

namespace Ui {
namespace {

constexpr auto kMinPreviewWidth = 20;

} // namespace

AbstractSingleMediaPreview::AbstractSingleMediaPreview(
	QWidget *parent,
	const style::ComposeControls &st,
	AttachControls::Type type)
: AbstractSinglePreview(parent)
, _st(st)
, _minThumbH(st::sendBoxAlbumGroupSize.height()
	+ st::sendBoxAlbumGroupSkipTop * 2)
, _controls(base::make_unique_q<AttachControlsWidget>(this, type)) {
}

AbstractSingleMediaPreview::~AbstractSingleMediaPreview() = default;

rpl::producer<> AbstractSingleMediaPreview::deleteRequests() const {
	return _controls->deleteRequests();
}

rpl::producer<> AbstractSingleMediaPreview::editRequests() const {
	return _controls->editRequests();
}

rpl::producer<> AbstractSingleMediaPreview::modifyRequests() const {
	return _photoEditorRequests.events();
}

void AbstractSingleMediaPreview::setSendWay(SendFilesWay way) {
	_sendWay = way;
	update();
}

SendFilesWay AbstractSingleMediaPreview::sendWay() const {
	return _sendWay;
}

void AbstractSingleMediaPreview::setSpoiler(bool spoiler) {
	_spoiler = spoiler
		? std::make_unique<SpoilerAnimation>([=] { update(); })
		: nullptr;
	update();
}

void AbstractSingleMediaPreview::setModifyAllowed(bool value) {
	_modifyAllowed = value;
}

void AbstractSingleMediaPreview::setCanShowHighQualityBadge(bool value) {
	_canShowHighQualityBadge = value;
	update();
}

void AbstractSingleMediaPreview::setCanShowAnimatedBadge(bool value) {
	_canShowAnimatedBadge = value;
	update();
}

void AbstractSingleMediaPreview::setVideoQuality(int quality) {
	_videoQuality = quality;
	update();
}

void AbstractSingleMediaPreview::setTtlSeconds(crl::time ttlSeconds) {
	_ttlSeconds = ttlSeconds;
	update();
}

bool AbstractSingleMediaPreview::hasSpoiler() const {
	return _spoiler != nullptr;
}

bool AbstractSingleMediaPreview::canHaveSpoiler() const {
	return supportsSpoilers();
}

QImage AbstractSingleMediaPreview::generatePriceTagBackground() const {
	return (_previewBlurred.isNull() ? _preview : _previewBlurred).toImage();
}

void AbstractSingleMediaPreview::preparePreview(QImage preview) {
	auto maxW = 0;
	auto maxH = 0;
	if (_animated && drawBackground()) {
		auto limitW = st::sendMediaPreviewSize;
		auto limitH = st::confirmMaxHeight;
		maxW = std::max(preview.width(), 1);
		maxH = std::max(preview.height(), 1);
		if (maxW * limitH > maxH * limitW) {
			if (maxW < limitW) {
				maxH = maxH * limitW / maxW;
				maxW = limitW;
			}
		} else {
			if (maxH < limitH) {
				maxW = maxW * limitH / maxH;
				maxH = limitH;
			}
		}
		const auto ratio = style::DevicePixelRatio();
		preview = Images::Prepare(
			std::move(preview),
			QSize(maxW, maxH) * ratio,
			{ .outer = { maxW, maxH } });
	}
	auto originalWidth = preview.width();
	auto originalHeight = preview.height();
	if (!originalWidth || !originalHeight) {
		originalWidth = originalHeight = 1;
	}
	_previewWidth = st::sendMediaPreviewSize;
	if (preview.width() < _previewWidth) {
		_previewWidth = std::max(preview.width(), kMinPreviewWidth);
	}
	auto maxthumbh = std::min(
		int(base::SafeRound(1.5 * _previewWidth)),
		st::confirmMaxHeight);
	_previewHeight = int(base::SafeRound(originalHeight
		* float64(_previewWidth)
		/ originalWidth));
	if (_previewHeight > maxthumbh) {
		_previewWidth = int(base::SafeRound(_previewWidth
			* float64(maxthumbh)
			/ _previewHeight));
		accumulate_max(_previewWidth, kMinPreviewWidth);
		_previewHeight = maxthumbh;
	}
	_previewLeft = (st::boxWideWidth - _previewWidth) / 2;
	if (_previewHeight < _minThumbH) {
		_previewTop = (_minThumbH - _previewHeight) / 2;
	}

	preview = std::move(preview).scaled(
		_previewWidth * style::DevicePixelRatio(),
		_previewHeight * style::DevicePixelRatio(),
		Qt::IgnoreAspectRatio,
		Qt::SmoothTransformation);
	preview = Images::Opaque(std::move(preview));
	_preview = PixmapFromImage(std::move(preview));
	_preview.setDevicePixelRatio(style::DevicePixelRatio());
	_previewBlurred = QPixmap();

	resize(width(), std::max(_previewHeight, _minThumbH));
}

bool AbstractSingleMediaPreview::isOverPreview(QPoint position) const {
	return QRect(
		_previewLeft,
		_previewTop,
		_previewWidth,
		_previewHeight).contains(position);
}

void AbstractSingleMediaPreview::resizeEvent(QResizeEvent *e) {
	_controls->moveToRight(
		st::boxPhotoPadding.right() + st::sendBoxAlbumGroupSkipRight,
		st::sendBoxAlbumGroupSkipTop,
		width());
}

void AbstractSingleMediaPreview::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);

	auto takenSpoiler = supportsSpoilers()
		? nullptr
		: base::take(_spoiler);
	const auto guard = gsl::finally([&] {
		if (takenSpoiler) {
			_spoiler = base::take(takenSpoiler);
		}
	});

	auto hq = std::optional<PainterHighQualityEnabler>();
	if (drawBackground()) {
		const auto &padding = st::boxPhotoPadding;
		const auto bgRect = QRect(
			padding.left(),
			0,
			width() - padding.left() - padding.right(),
			height());
		const auto radius = st::bubbleRadiusSmall;
		auto clipPath = QPainterPath();
		clipPath.addRoundedRect(bgRect, radius, radius);
		hq.emplace(p);
		p.setClipPath(clipPath);
		if (_previewLeft > padding.left()) {
			p.fillRect(
				padding.left(),
				_previewTop,
				_previewLeft - padding.left(),
				_previewHeight,
				_st.files.confirmBg);
		}
		if ((_previewLeft + _previewWidth) < (width() - padding.right())) {
			p.fillRect(
				_previewLeft + _previewWidth,
				_previewTop,
				width() - padding.right() - _previewLeft - _previewWidth,
				_previewHeight,
				_st.files.confirmBg);
		}
		if (_previewTop > 0) {
			p.fillRect(
				padding.left(),
				0,
				width() - padding.right() - padding.left(),
				height(),
				_st.files.confirmBg);
		}
	}

	if (_spoiler && _previewBlurred.isNull()) {
		_previewBlurred = BlurredPreviewFromPixmap(_preview, RectPart::None);
	}
	if (_spoiler || !tryPaintAnimation(p)) {
		const auto &pixmap = _spoiler ? _previewBlurred : _preview;
		const auto position = QPoint(_previewLeft, _previewTop);
		p.drawPixmap(position, pixmap);
		if (_spoiler) {
			const auto paused = On(PowerSaving::kChatSpoiler);
			FillSpoilerRect(
				p,
				QRect(position, pixmap.size() / pixmap.devicePixelRatio()),
				DefaultImageSpoiler().frame(
					_spoiler->index(crl::now(), paused)));
		}
	}
	if (_animated && !isAnimatedPreviewReady() && !_spoiler) {
		const auto innerSize = st::msgFileLayout.thumbSize;
		auto inner = QRect(
			_previewLeft + (_previewWidth - innerSize) / 2,
			_previewTop + (_previewHeight - innerSize) / 2,
			innerSize,
			innerSize);
		p.setPen(Qt::NoPen);
		p.setBrush(st::msgDateImgBg);

		{
			auto hq = PainterHighQualityEnabler(p);
			p.drawEllipse(inner);
		}

		auto icon = &st::historyFileInPlay;
		icon->paintInCenter(p, inner);
	}
	if (_canShowHighQualityBadge && _sendWay.sendLargePhotos()) {
		PaintHighQualityBadge(
			p,
			_st,
			QRect(_previewLeft, _previewTop, _previewWidth, _previewHeight));
	}
	if (_canShowAnimatedBadge) {
		PaintAnimatedBadge(
			p,
			_st,
			QRect(_previewLeft, _previewTop, _previewWidth, _previewHeight));
	}
	if (_videoQuality && _sendWay.sendImagesAsPhotos()) {
		PaintVideoQualityBadge(
			p,
			QRect(_previewLeft, _previewTop, _previewWidth, _previewHeight),
			_videoQuality);
	}
	if (_ttlSeconds && _sendWay.sendImagesAsPhotos()) {
		PaintMediaTtlBadge(
			p,
			QRect(_previewLeft, _previewTop, _previewWidth, _previewHeight),
			_ttlSeconds);
	}
}

void AbstractSingleMediaPreview::mousePressEvent(QMouseEvent *e) {
	if (isOverPreview(e->pos())) {
		_pressed = true;
	}
}

void AbstractSingleMediaPreview::mouseMoveEvent(QMouseEvent *e) {
	applyCursor((canModify() && isOverPreview(e->pos()))
		? style::cur_pointer
		: style::cur_default);
}

void AbstractSingleMediaPreview::mouseReleaseEvent(QMouseEvent *e) {
	if (base::take(_pressed) && isOverPreview(e->pos())) {
		if (e->button() == Qt::LeftButton && canModify()) {
			_photoEditorRequests.fire({});
		}
	}
}

bool AbstractSingleMediaPreview::canModify() const {
	// Video edits only apply when the file is sent as a video.
	return isPhoto()
		|| (_modifyAllowed && _sendWay.sendImagesAsPhotos());
}

void AbstractSingleMediaPreview::applyCursor(style::cursor cursor) {
	if (_cursor != cursor) {
		_cursor = cursor;
		setCursor(_cursor);
	}
}

int AbstractSingleMediaPreview::previewLeft() const {
	return _previewLeft;
}

int AbstractSingleMediaPreview::previewTop() const {
	return _previewTop;
}

int AbstractSingleMediaPreview::previewWidth() const {
	return _previewWidth;
}

int AbstractSingleMediaPreview::previewHeight() const {
	return _previewHeight;
}

void AbstractSingleMediaPreview::setAnimated(bool animated) {
	_animated = animated;
}

bool AbstractSingleMediaPreview::isPhoto() const {
	return drawBackground()
		&& !isAnimatedPreviewReady()
		&& !_animated;
}

} // namespace Ui
