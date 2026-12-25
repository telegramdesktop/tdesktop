/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "editor/photo_editor_common.h"
#include "media/media_video_encode.h"

namespace Editor {

inline constexpr auto kMaxGifSize = 10 * 1024 * 1024;

[[nodiscard]] constexpr bool DefaultVideoAsGif(bool hasAudio, int64 size) {
	return !hasAudio && (size <= kMaxGifSize);
}

struct VideoModifications {
	PhotoModifications geometry;
	crl::time from = 0;
	crl::time till = 0;
	crl::time cover = 0;
	// Target shorter side, zero means the original resolution is kept.
	int quality = 0;
	bool gif = false;
	QRect canvasMediaRect;
};

struct VideoEditorData {
	EditorData editor;

	QString hint;

	QSize exactSize;
	std::optional<Media::Encode::CanvasBackground> canvas;

	crl::time maxDuration = 0;
	crl::time minDuration = 0;
	float64 fpsLimit = 0.;
	bool removeAudio = false;
	bool allowQuality = false;
	bool allowGif = true;
	bool webmSticker = false;
	// Set when the file is re-encoded even with no modifications at all.
	bool transcodeAlways = false;
	bool transcodeForGif = false;
};

[[nodiscard]] QSize EditedFrameSize(
	QSize dimensions,
	const PhotoModifications &geometry);

[[nodiscard]] crl::time CutTill(crl::time till, crl::time duration);

[[nodiscard]] bool VideoNeedsConversion(
	const QString &mime,
	int64 size,
	bool gif);

[[nodiscard]] bool VideoEdited(
	const VideoModifications &modifications,
	QSize dimensions,
	crl::time duration,
	bool hasAudio,
	int64 sourceSize);

[[nodiscard]] Media::Encode::VideoSource ComposeVideoSource(
	const QString &path,
	const VideoModifications &modifications,
	const VideoEditorData &data,
	bool coverNeeded);

[[nodiscard]] QImage ExtractCoverImage(
	const QString &path,
	const QByteArray &content,
	const VideoModifications &modifications,
	QSize dimensions,
	int side,
	const VideoEditorData *data = nullptr);

} // namespace Editor
