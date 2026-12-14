/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "editor/video/video_editor_common.h"
#include "editor/photo_editor_common.h"
#include "ui/chat/attach/attach_send_files_way.h"
#include "ui/rect_part.h"

#include <QtCore/QSemaphore>
#include <deque>

class QPainter;

namespace style {
struct ComposeControls;
} // namespace style

namespace Ui {

class RpWidget;
class SendFilesWay;

struct PreparedFileInformation {
	struct Image {
		QImage data;
		QByteArray bytes;
		QByteArray format;
		bool animated = false;
		Editor::PhotoModifications modifications;
	};
	struct Song {
		crl::time duration = -1;
		QString title;
		QString performer;
		QImage cover;
		bool isOggOpus = false;
	};
	struct Video {
		bool isGifv = false;
		bool isWebmSticker = false;
		bool supportsStreaming = false;
		bool hasAudio = false;
		bool thumbnailPending = false;
		crl::time duration = -1;
		// Raw frame, never modified.
		QImage thumbnail;
		// Where |thumbnail| starts in the file, zero for its first frame.
		crl::time thumbnailTime = 0;
		Editor::VideoModifications modifications;
	};

	QString filemime;
	std::variant<v::null_t, Image, Song, Video> media;
};

enum class AlbumType {
	None,
	PhotoVideo,
	Music,
	File,
};

struct PreparedFileArchive {
	QString folder;
	QString root;
	QStringList paths;
	QStringList names;
};

struct PreparedFile {
	// File-s can be grouped if 'groupFiles'.
	// File-s + Photo-s can be grouped if 'groupFiles && !sendImagesAsPhotos'.
	// Photo-s can be grouped if 'groupFiles'.
	// Photo-s + Video-s can be grouped if 'groupFiles && sendImagesAsPhotos'.
	// Video-s can be grouped if 'groupFiles'.
	// Music-s can be grouped if 'groupFiles'.
	enum class Type {
		None,
		Photo,
		Video,
		Music,
		File,
	};

	PreparedFile(const QString &path);
	PreparedFile(PreparedFile &&other);
	PreparedFile &operator=(PreparedFile &&other);
	~PreparedFile();

	[[nodiscard]] bool canBeInAlbumType(AlbumType album) const;
	[[nodiscard]] bool canSendAsVoice() const;
	[[nodiscard]] AlbumType albumType(bool sendImagesAsPhotos) const;
	[[nodiscard]] bool isSticker() const;
	[[nodiscard]] bool isVideoFile() const;
	[[nodiscard]] bool isGifv() const;
	[[nodiscard]] bool canUseHighQualityPhoto() const;
	[[nodiscard]] bool hasAnimatedEditScene() const;
	[[nodiscard]] bool hasAudioEditScene() const;
	[[nodiscard]] bool hasSilentAnimatedEdit() const;
	[[nodiscard]] bool sendsVideoAsGif() const;

	[[nodiscard]] bool canEditVideo() const;

	[[nodiscard]] int videoQuality() const;
	[[nodiscard]] int64 memoryUsage() const;

	// Assigned on demand, so deferred work can find this entry back.
	int64 id = 0;
	QString path;
	QString displayName;
	TextWithTags caption;
	QByteArray content;
	int64 size = 0;
	std::unique_ptr<PreparedFileInformation> information;
	std::unique_ptr<PreparedFile> videoCover;
	QImage preview;
	QSize shownDimensions;
	QSize originalDimensions;
	Type type = Type::File;
	crl::time ttlSeconds = 0;
	bool spoiler = false;
	bool sendAsVoice = false;
	bool selected = false;
	bool sendLargePhotos = false;
	std::shared_ptr<Media::Encode::Job> animationJob;
	std::shared_ptr<PreparedFileArchive> archive;
	std::shared_ptr<const QString> temporaryPath;
};

[[nodiscard]] bool CanBeInAlbumType(PreparedFile::Type type, AlbumType album);
[[nodiscard]] bool InsertTextOnImageCancel(const QString &text);

struct PreparedList {
	enum class Error {
		None,
		NonLocalUrl,
		Directory,
		EmptyFile,
		TooLargeFile,
	};

	PreparedList() = default;
	PreparedList(Error error, QString errorData)
	: error(error)
	, errorData(errorData) {
	}
	PreparedList(PreparedList &&other) = default;
	PreparedList &operator=(PreparedList &&other) = default;

	[[nodiscard]] bool canAddCaption(bool compress) const;
	[[nodiscard]] bool canMoveCaption(
		bool sendingAlbum,
		bool compress) const;
	[[nodiscard]] bool canChangePrice(
		bool sendingAlbum,
		bool compress) const;
	[[nodiscard]] bool canBeSentInSlowmode() const;
	[[nodiscard]] bool canBeSentInSlowmodeWith(
		const PreparedList &other) const;

	[[nodiscard]] bool hasGroupOption(bool slowmode) const;
	[[nodiscard]] bool hasSendImagesAsPhotosOption(bool slowmode) const;
	[[nodiscard]] bool canHaveEditorHintLabel() const;
	[[nodiscard]] bool hasSticker() const;
	[[nodiscard]] bool hasSpoilerMenu(bool compress) const;
	[[nodiscard]] bool hasSendLargePhotosOption(bool compress) const;
	[[nodiscard]] int64 memoryUsage() const;

	Error error = Error::None;
	QString errorData;
	std::vector<PreparedFile> files;
	std::deque<PreparedFile> filesToProcess;
	std::optional<bool> overrideSendImagesAsPhotos;
	std::optional<bool> overrideGroupFiles;
	uint64 price = 0;
	bool invertCaption = false;
};

struct PreparedGroup {
	PreparedList list;
	AlbumType type = AlbumType::None;
};

[[nodiscard]] std::vector<PreparedGroup> DivideByGroups(
	PreparedList &&list,
	SendFilesWay way,
	bool slowmode);

struct PreparedBundle {
	std::vector<PreparedGroup> groups;
	SendFilesWay way;
	int totalCount = 0;
	bool ctrlShiftEnter = false;
};
[[nodiscard]] std::shared_ptr<PreparedBundle> PrepareFilesBundle(
	std::vector<PreparedGroup> groups,
	SendFilesWay way,
	bool ctrlShiftEnter);
[[nodiscard]] std::shared_ptr<PreparedBundle> MakeSingleFileBundle(
	PreparedList &&list);

[[nodiscard]] int MaxAlbumItems();
[[nodiscard]] bool ValidateThumbDimensions(int width, int height);

[[nodiscard]] QPixmap PrepareSongCoverForThumbnail(QImage image, int size);

[[nodiscard]] QPixmap BlurredPreviewFromPixmap(
	QPixmap pixmap,
	RectParts corners);

void PaintHighQualityBadge(
	QPainter &p,
	const style::ComposeControls &st,
	QRect rect,
	RectPart origin = RectPart::BottomLeft);

void PaintAnimatedBadge(
	QPainter &p,
	const style::ComposeControls &st,
	QRect rect,
	RectPart origin = RectPart::BottomRight);

void PaintMediaTtlBadge(QPainter &p, QRect preview, crl::time ttlSeconds);

void PaintVideoQualityBadge(QPainter &p, QRect preview, int quality);

} // namespace Ui
