/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "editor/video/video_editor_common.h"

#include "core/mime_type.h"
#include "media/media_video_frames.h"

namespace Editor {

QSize EditedFrameSize(QSize dimensions, const PhotoModifications &geometry) {
	if (dimensions.isEmpty()) {
		return {};
	}
	const auto full = QRect(QPoint(), dimensions);
	const auto crop = geometry.crop.isValid()
		? (geometry.crop & full)
		: full;
	auto result = crop.isEmpty() ? full.size() : crop.size();
	if (((geometry.angle / 90) % 2) != 0) {
		result.transpose();
	}
	return result;
}

crl::time CutTill(crl::time till, crl::time duration) {
	return (till > 0 && till < duration) ? till : 0;
}

bool VideoNeedsConversion(const QString &mime, int64 size, bool gif) {
	// A GIF is sent as an animated mp4, so re-encode anything else.
	return (gif ? (mime != u"video/mp4"_q) : !Core::IsMimeSentAsVideo(mime))
		&& (size < Media::Encode::MaxTranscodeSourceSize());
}

bool VideoEdited(
		const VideoModifications &modifications,
		QSize dimensions,
		crl::time duration,
		bool hasAudio,
		int64 sourceSize) {
	const auto &geometry = modifications.geometry;
	const auto full = QRect(QPoint(), dimensions);
	// Either the audio has to be dropped, or an empty track has to be added.
	const auto audioChanged = modifications.gif
		? hasAudio
		: DefaultVideoAsGif(hasAudio, sourceSize);
	return (modifications.quality > 0)
		|| audioChanged
		|| geometry.angle
		|| geometry.flipped
		|| !modifications.canvasMediaRect.isEmpty()
		|| (geometry.crop.isValid() && (geometry.crop != full))
		|| (modifications.from > 0)
		|| CutTill(modifications.till, duration);
}

Media::Encode::VideoSource ComposeVideoSource(
		const QString &path,
		const VideoModifications &modifications,
		const VideoEditorData &data,
		bool coverNeeded) {
	const auto &geometry = modifications.geometry;
	return {
		.path = path,
		.targetShorterSide = (data.exactSize.isEmpty()
			? modifications.quality
			: 0),
		.exactSize = data.exactSize,
		.crop = geometry.crop,
		.rotation = geometry.angle,
		.flipped = geometry.flipped,
		.from = modifications.from,
		.till = modifications.till,
		.mode = (data.webmSticker
			? Media::Encode::VideoSource::Mode::WebmSticker
			: Media::Encode::VideoSource::Mode::Mp4),
		.removeAudio = (data.removeAudio || modifications.gif),
		.silentAudio = (!data.removeAudio && !modifications.gif),
		.fpsLimit = data.fpsLimit,
		.coverPosition = (coverNeeded
			? modifications.cover
			: crl::time(-1)),
		.canvas = data.canvas,
		.canvasMediaRect = modifications.canvasMediaRect,
	};
}

QImage ExtractCoverImage(
		const QString &path,
		const QByteArray &content,
		const VideoModifications &modifications,
		QSize dimensions,
		int side,
		const VideoEditorData *data) {
	if (dimensions.isEmpty() || side <= 0) {
		return {};
	}
	auto mods = modifications.geometry;
	mods.paint = nullptr;
	const auto crop = mods.crop;
	const auto cropSide = crop.isValid()
		? std::min(crop.width(), crop.height())
		: std::min(dimensions.width(), dimensions.height());
	const auto ratio = (cropSide > 0)
		? std::min(side / float64(cropSide), 1.)
		: 1.;
	const auto box = QSize(
		std::max(int(base::SafeRound(dimensions.width() * ratio)), 2),
		std::max(int(base::SafeRound(dimensions.height() * ratio)), 2));
	auto frame = Media::Video::ExtractFrame(
		path,
		content,
		modifications.cover,
		box,
		modifications.till);
	if (frame.isNull()) {
		return {};
	}
	if (crop.isValid()) {
		const auto scale = frame.width() / float64(dimensions.width());
		mods.crop = QRect(
			int(base::SafeRound(crop.x() * scale)),
			int(base::SafeRound(crop.y() * scale)),
			std::max(int(base::SafeRound(crop.width() * scale)), 1),
			std::max(int(base::SafeRound(crop.height() * scale)), 1));
	}
	auto result = ImageModified(std::move(frame), mods);
	if (data && data->canvas && !data->exactSize.isEmpty()) {
		const auto &exact = data->exactSize;
		const auto canvas = QSize(
			side,
			side * exact.height() / exact.width());
		const auto k = canvas.width() / float64(exact.width());
		const auto &media = modifications.canvasMediaRect;
		const auto placement = media.isEmpty()
			? QRect()
			: QRectF(
				media.x() * k,
				media.y() * k,
				media.width() * k,
				media.height() * k).toRect();
		result = Media::Encode::FitOnCanvas(
			result,
			canvas,
			*data->canvas,
			placement);
	}
	return result;
}

} // namespace Editor
