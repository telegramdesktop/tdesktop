/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "storage/storage_media_prepare.h"

#include "core/crash_reports.h"
#include "core/mime_type.h"
#include "data/data_document.h"
#include "editor/scene/scene.h"
#include "editor/scene/scene_item_sticker.h"
#include "editor/photo_editor_common.h"
#include "ffmpeg/ffmpeg_bytes_io_wrap.h"
#include "ffmpeg/ffmpeg_utility.h"
#include "lang/lang_keys.h"
#include "media/audio/media_audio.h"
#include "platform/platform_file_utilities.h"
#include "storage/localimageloader.h"
#include "ui/chat/attach/attach_prepare.h"
#include "ui/image/image_prepare.h"

#include <QtCore/QSemaphore>
#include <QtCore/QMimeData>

namespace Storage {
namespace {

using Ui::PreparedFileInformation;
using Ui::PreparedFile;
using Ui::PreparedList;

using Image = PreparedFileInformation::Image;

bool ValidPhotoForAlbum(
		const Image &image,
		const QString &mime) {
	Expects(!image.data.isNull());

	if (image.animated
		|| (!mime.isEmpty() && !mime.startsWith(u"image/"))) {
		return false;
	}
	const auto width = image.data.width();
	const auto height = image.data.height();
	return Ui::ValidateThumbDimensions(width, height);
}

bool ValidVideoForAlbum(const PreparedFileInformation::Video &video) {
	const auto width = video.thumbnail.width();
	const auto height = video.thumbnail.height();
	return Ui::ValidateThumbDimensions(width, height);
}

QSize PrepareShownDimensions(const QImage &preview, int sideLimit) {
	const auto result = preview.size();
	return (result.width() > sideLimit || result.height() > sideLimit)
		? result.scaled(sideLimit, sideLimit, Qt::KeepAspectRatio)
		: result;
}

[[nodiscard]] Editor::AudioTrack AudioTrackFromSong(
		const QString &path,
		const QByteArray &content,
		PreparedFileInformation::Song &&song) {
	if (song.duration <= 0) {
		return {};
	}
	if (!Ui::ValidateThumbDimensions(
			song.cover.width(),
			song.cover.height())) {
		song.cover = QImage();
	}
	return {
		.path = path,
		.content = content,
		.title = std::move(song.title),
		.performer = std::move(song.performer),
		.cover = std::move(song.cover),
		.duration = song.duration,
	};
}

[[nodiscard]] bool IsAudioFile(const QString &path, const QString &mime) {
	return mime.startsWith(u"audio/"_q)
		|| (!path.isEmpty()
			&& (Core::DetectNameType(path) == Core::NameType::Audio));
}

[[nodiscard]] bool AudioStreamDecodable(
		const QString &path,
		const QByteArray &content) {
	using namespace FFmpeg;
	auto bytesWrap = ReadBytesWrap{
		.size = int64(content.size()),
		.data = reinterpret_cast<const uchar*>(content.constData()),
	};
	auto fileWrap = ReadFileWrap();
	auto input = FormatPointer();
	if (!content.isEmpty()) {
		input = MakeFormatPointer(
			&bytesWrap,
			&ReadBytesWrap::Read,
			nullptr,
			&ReadBytesWrap::Seek);
	} else {
		fileWrap.file.setFileName(path);
		if (!fileWrap.file.open(QIODevice::ReadOnly)) {
			return false;
		}
		input = MakeFormatPointer(
			&fileWrap,
			&ReadFileWrap::Read,
			nullptr,
			&ReadFileWrap::Seek);
	}
	if (!input
		|| AvErrorWrap(avformat_find_stream_info(input.get(), nullptr))) {
		return false;
	}
	auto decoder = (const AVCodec*)nullptr;
	const auto index = av_find_best_stream(
		input.get(),
		AVMEDIA_TYPE_AUDIO,
		-1,
		-1,
		&decoder,
		0);
	return (index >= 0) && (decoder != nullptr);
}

void PrepareDetailsInParallel(PreparedList &result, int previewWidth) {
	Expects(result.files.size() <= Ui::MaxAlbumItems());

	if (result.files.empty()) {
		return;
	}
	const auto sideLimit = PhotoSideLimit(); // Get on main thread.
	QSemaphore semaphore;
	for (auto &file : result.files) {
		crl::async([=, &semaphore, &file] {
			PrepareDetails(file, previewWidth, sideLimit);
			semaphore.release();
		});
	}
	semaphore.acquire(result.files.size());
}

} // namespace

bool IsAcceptableStoryDragState(MimeDataState state) {
	using State = MimeDataState;
	return state == State::Image
		|| state == State::Media
		|| state == State::PhotoFiles
		|| state == State::PhotoFilesArchive
		|| state == State::MediaFiles
		|| state == State::MediaFilesArchive;
}

bool ValidatePhotoEditorMediaDragData(
		not_null<const QMimeData*> data,
		bool composeAnimated,
		bool composeSound) {
	const auto urls = Core::ReadMimeUrls(data);
	if (urls.size() > 1) {
		return false;
	} else if (data->hasImage()) {
		return true;
	}

	if (!urls.isEmpty()) {
		const auto url = urls.front();
		if (url.isLocalFile()) {
			using namespace Core;
			const auto file = Platform::File::UrlToLocal(url);
			const auto mime = MimeTypeForFile(QFileInfo(file)).name();
			return (composeAnimated && FileLoadTask::IsVideoFile(file, mime))
				|| (composeSound && IsAudioFile(file, mime))
				|| (FileIsImage(file, mime)
					&& !Images::DetectFormat(file).isEmpty());
		}
	}

	return false;
}

PhotoEditorMedia ReadPhotoEditorMedia(
		const QString &path,
		const QByteArray &content,
		std::optional<int64> maxSize) {
	const auto limit = maxSize.value_or(Images::kReadBytesLimit);
	if (path.isEmpty() && content.size() > limit) {
		return {};
	}
	const auto mime = path.isEmpty()
		? Core::MimeTypeForData(content).name()
		: Core::MimeTypeForFile(QFileInfo(path)).name();
	if (IsAudioFile(path, mime)) {
		return { .audio = ReadPhotoEditorAudio(path, content) };
	}
	const auto information = FileLoadTask::ReadMediaInformation(
		path,
		content,
		mime);
	if (const auto image = std::get_if<Image>(&information->media)) {
		return { .image = std::move(image->data) };
	}
	using Video = PreparedFileInformation::Video;
	if (const auto video = std::get_if<Video>(&information->media)) {
		if (!path.isEmpty()
			&& QFileInfo(path).size() > limit) {
			return {};
		}
		return {
			.image = std::move(video->thumbnail),
			.videoPath = path,
			.videoContent = content,
			.videoDuration = video->duration,
			.videoHasAudio = (video->hasAudio
				&& AudioStreamDecodable(path, content)),
		};
	}
	using Song = PreparedFileInformation::Song;
	if (const auto song = std::get_if<Song>(&information->media)) {
		return {
			.audio = AudioTrackFromSong(path, content, std::move(*song)),
		};
	}
	return {};
}

void ReadPhotoEditorMediaAsync(
		const QString &path,
		const QByteArray &content,
		Fn<void(PhotoEditorMedia&&)> done,
		std::optional<int64> maxSize) {
	crl::async([=] {
		auto media = ReadPhotoEditorMedia(path, content, maxSize);
		crl::on_main([=, media = std::move(media)]() mutable {
			done(std::move(media));
		});
	});
}

Editor::AudioTrack ReadPhotoEditorAudio(
		const QString &path,
		const QByteArray &content) {
	if (path.isEmpty() && content.isEmpty()) {
		return {};
	}
	using Song = PreparedFileInformation::Song;
	auto information = Media::Player::PrepareForSending(path, content);
	const auto song = std::get_if<Song>(&information.media);
	return song
		? AudioTrackFromSong(path, content, std::move(*song))
		: Editor::AudioTrack();
}

bool ValidateEditMediaDragData(
		not_null<const QMimeData*> data,
		Ui::AlbumType albumType) {
	const auto urls = Core::ReadMimeUrls(data);
	if (urls.size() > 1) {
		return false;
	} else if (data->hasImage()) {
		return (albumType != Ui::AlbumType::Music);
	}

	if (albumType == Ui::AlbumType::PhotoVideo && !urls.isEmpty()) {
		const auto url = urls.front();
		if (url.isLocalFile()) {
			using namespace Core;
			const auto info = QFileInfo(Platform::File::UrlToLocal(url));
			return IsMimeAcceptedForPhotoVideoAlbum(MimeTypeForFile(info).name());
		}
	}

	return true;
}

MimeDataState ComputeMimeDataState(const QMimeData *data) {
	if (!data || data->hasFormat(u"application/x-td-forward"_q)) {
		return MimeDataState::None;
	}

	if (data->hasImage()) {
		return MimeDataState::Image;
	}

	const auto urls = Core::ReadMimeUrls(data);
	if (urls.isEmpty()) {
		return MimeDataState::None;
	}

	auto allAreSmallImages = true;
	auto allAreMedia = true;
	for (const auto &url : urls) {
		if (!url.isLocalFile()) {
			return MimeDataState::None;
		}
		const auto file = Platform::File::UrlToLocal(url);

		const auto info = QFileInfo(file);
		if (info.isDir()) {
			return (urls.size() == 1)
				? MimeDataState::Folder
				: MimeDataState::None;
		}

		using namespace Core;
		const auto filesize = info.size();
		if (filesize > kFileSizePremiumLimit) {
			return MimeDataState::None;
		//} else if (filesize > kFileSizeLimit) {
		//	return MimeDataState::PremiumFile;
		} else if (allAreSmallImages) {
			if (filesize > Images::kReadBytesLimit) {
				allAreSmallImages = false;
			} else {
				const auto mime = MimeTypeForFile(info).name();
				if (mime == u"image/gif"_q
					|| !FileIsImage(file, mime)
					|| Images::DetectFormat(file).isEmpty()) {
					allAreSmallImages = false;
				}
			}
		}
		if (allAreMedia) {
			const auto type = DetectNameType(file);
			if (type != NameType::Image && type != NameType::Video) {
				allAreMedia = false;
			}
		}
	}
	return allAreSmallImages
		? MimeDataState::PhotoFiles
		: allAreMedia
		? MimeDataState::MediaFiles
		: (urls.size() > 1)
		? MimeDataState::FilesArchive
		: MimeDataState::Files;
}

PreparedList PrepareMediaList(
		const QList<QUrl> &files,
		int previewWidth,
		bool premium,
		Fn<void(const PreparedList &)> errorCallback) {
	auto locals = QStringList();
	locals.reserve(files.size());
	for (const auto &url : files) {
		if (!url.isLocalFile()) {
			auto errorResult = PreparedList(
				PreparedList::Error::NonLocalUrl,
				url.toDisplayString());
			if (!errorCallback) {
				return errorResult;
			}
			errorCallback(errorResult);
			continue;
		}
		locals.push_back(Platform::File::UrlToLocal(url));
	}
	return PrepareMediaList(
		locals,
		previewWidth,
		premium,
		std::move(errorCallback));
}

PreparedList PrepareMediaList(
		const QStringList &files,
		int previewWidth,
		bool premium,
		Fn<void(const PreparedList &)> errorCallback) {
	auto result = PreparedList();
	result.files.reserve(files.size());
	for (const auto &file : files) {
		const auto fileinfo = QFileInfo(file);
		const auto filesize = fileinfo.size();
		if (fileinfo.isDir()) {
			auto errorResult = PreparedList(
				PreparedList::Error::Directory,
				file);
			if (!errorCallback) {
				return errorResult;
			}
			errorCallback(errorResult);
			continue;
		} else if (!fileinfo.exists()
			|| !fileinfo.isFile()
			|| !fileinfo.isReadable()
			|| filesize <= 0) {
			auto errorResult = PreparedList(
				PreparedList::Error::EmptyFile,
				file);
			if (!errorCallback) {
				return errorResult;
			}
			errorCallback(errorResult);
			continue;
		} else if (filesize > kFileSizePremiumLimit
			|| (filesize > kFileSizeLimit && !premium)) {
			auto errorResult = PreparedList(
				PreparedList::Error::TooLargeFile,
				file);
			errorResult.files.emplace_back(file);
			errorResult.files.back().size = filesize;
			if (!errorCallback) {
				return errorResult;
			}
			errorCallback(errorResult);
			continue;
		}
		if (result.files.size() < Ui::MaxAlbumItems()) {
			result.files.emplace_back(file);
			result.files.back().size = filesize;
		} else {
			result.filesToProcess.emplace_back(file);
			result.filesToProcess.back().size = filesize;
		}
	}
	PrepareDetailsInParallel(result, previewWidth);
	return result;
}

PreparedList PrepareMediaFromImage(
		QImage &&image,
		QByteArray &&content,
		int previewWidth) {
	Expects(!image.isNull());

	auto result = PreparedList();
	auto file = PreparedFile(QString());
	file.content = content;
	if (file.content.isEmpty()) {
		file.information = std::make_unique<PreparedFileInformation>();
		const auto animated = false;
		FileLoadTask::FillImageInformation(
			std::move(image),
			animated,
			file.information);
	}
	result.files.push_back(std::move(file));
	PrepareDetailsInParallel(result, previewWidth);
	return result;
}

std::optional<PreparedList> PreparedFileFromFilesDialog(
		FileDialog::OpenResult &&result,
		Fn<bool(const Ui::PreparedList&)> checkResult,
		Fn<void(tr::phrase<>)> errorCallback,
		int previewWidth,
		bool premium) {
	if (result.paths.isEmpty() && result.remoteContent.isEmpty()) {
		return std::nullopt;
	}

	auto list = result.remoteContent.isEmpty()
		? PrepareMediaList(result.paths, previewWidth, premium)
		: PrepareMediaFromImage(
			QImage(),
			std::move(result.remoteContent),
			previewWidth);
	if (list.error != PreparedList::Error::None) {
		errorCallback(tr::lng_send_media_invalid_files);
		return std::nullopt;
	} else if (!checkResult(list)) {
		return std::nullopt;
	} else {
		return list;
	}
}

void PrepareDetails(PreparedFile &file, int previewWidth, int sideLimit) {
	if (!file.path.isEmpty()) {
		file.information = FileLoadTask::ReadMediaInformation(
			file.path,
			QByteArray(),
			Core::MimeTypeForFile(QFileInfo(file.path)).name());
	} else if (!file.content.isEmpty()) {
		file.information = FileLoadTask::ReadMediaInformation(
			QString(),
			file.content,
			Core::MimeTypeForData(file.content).name());
	} else {
		Assert(file.information != nullptr);
	}

	using Video = PreparedFileInformation::Video;
	using Song = PreparedFileInformation::Song;
	if (const auto image = std::get_if<Image>(
			&file.information->media)) {
		Assert(!image->data.isNull());
		if (ValidPhotoForAlbum(*image, file.information->filemime)) {
			UpdateImageDetails(file, previewWidth, sideLimit);
			file.type = PreparedFile::Type::Photo;
		} else {
			file.originalDimensions = image->data.size();
			if (image->animated) {
				file.type = PreparedFile::Type::None;
			}
		}
	} else if (const auto video = std::get_if<Video>(
			&file.information->media)) {
		if (ValidVideoForAlbum(*video)) {
			video->modifications.gif = Editor::DefaultVideoAsGif(
				video->hasAudio,
				file.path.isEmpty() ? file.content.size() : file.size);
			UpdateVideoDetails(file, previewWidth, sideLimit);
			file.type = PreparedFile::Type::Video;
		}
	} else if (v::is<Song>(file.information->media)) {
		file.type = PreparedFile::Type::Music;
	}
}

VideoDetails ComputeVideoDetails(
		const QImage &thumbnail,
		const Editor::PhotoModifications &geometry,
		int previewWidth,
		int sideLimit) {
	if (thumbnail.isNull()) {
		return {};
	}
	// The thumbnail stays raw, the modifications are applied on read.
	auto preview = geometry
		? Editor::ImageModified(base::duplicate(thumbnail), geometry)
		: base::duplicate(thumbnail);
	Assert(!preview.isNull());
	auto result = VideoDetails{
		.originalDimensions = preview.size(),
		.shownDimensions = PrepareShownDimensions(preview, sideLimit),
	};
	// Blur whichever of the source and the result has fewer pixels. Blurring
	// a full resolution frame allocates and works by the source pixel count,
	// and washes the blur out in proportion to how much is scaled away, so a
	// 4K video ended up with a far sharper preview than a small one.
	const auto width = previewWidth * style::DevicePixelRatio();
	auto opaque = Images::Opaque(std::move(preview));
	result.preview = (opaque.width() > width)
		? Images::Blur(
			opaque.scaledToWidth(width, Qt::SmoothTransformation))
		: Images::Blur(std::move(opaque)).scaledToWidth(
			width,
			Qt::SmoothTransformation);
	Assert(!result.preview.isNull());
	result.preview.setDevicePixelRatio(style::DevicePixelRatio());
	return result;
}

void ApplyVideoDetails(PreparedFile &file, VideoDetails &&details) {
	if (details.preview.isNull()) {
		return;
	}
	file.originalDimensions = details.originalDimensions;
	file.shownDimensions = details.shownDimensions;
	file.preview = std::move(details.preview);
}

void UpdateVideoDetails(
		PreparedFile &file,
		int previewWidth,
		int sideLimit) {
	using Video = PreparedFileInformation::Video;
	const auto video = std::get_if<Video>(&file.information->media);
	if (!video) {
		return;
	}
	ApplyVideoDetails(
		file,
		ComputeVideoDetails(
			video->thumbnail,
			video->modifications.geometry,
			previewWidth,
			sideLimit));
}

void UpdateImageDetails(
		PreparedFile &file,
		int previewWidth,
		int sideLimit) {
	const auto image = std::get_if<Image>(&file.information->media);
	if (!image) {
		return;
	}
	Assert(!image->data.isNull());
	auto preview = image->modifications
		? Editor::ImageModified(image->data, image->modifications)
		: image->data;
	Assert(!preview.isNull());
	file.originalDimensions = preview.size();
	file.shownDimensions = PrepareShownDimensions(preview, sideLimit);
	const auto toWidth = std::min(
		previewWidth,
		style::ConvertScale(preview.width())
	) * style::DevicePixelRatio();
	auto scaled = preview.scaledToWidth(
		toWidth,
		Qt::SmoothTransformation);
	if (scaled.isNull()) {
		CrashReports::SetAnnotation("Info", QString("%1x%2:%3*%4->%5;%6x%7"
		).arg(preview.width()).arg(preview.height()
		).arg(previewWidth).arg(style::DevicePixelRatio()
		).arg(toWidth
		).arg(scaled.width()).arg(scaled.height()));
		Unexpected("Scaled is null.");
	}
	Assert(!scaled.isNull());
	file.preview = Images::Opaque(std::move(scaled));
	Assert(!file.preview.isNull());
	file.preview.setDevicePixelRatio(style::DevicePixelRatio());
}

std::vector<not_null<DocumentData*>> ExtractStickersFromScene(
		const Editor::Scene &scene) {
	const auto allItems = scene.items();

	return ranges::views::all(
		allItems
	) | ranges::views::filter([](const Editor::Scene::ItemPtr &i) {
		return i->isVisible() && (i->type() == Editor::ItemSticker::Type);
	}) | ranges::views::transform([](const Editor::Scene::ItemPtr &i) {
		return static_cast<Editor::ItemSticker*>(i.get())->sticker();
	}) | ranges::to_vector;
}

bool ApplyModifications(PreparedList &list, bool composeAnimated) {
	auto applied = false;
	const auto apply = [&](PreparedFile &file, QSize strictSize = {}) {
		const auto image = std::get_if<Image>(&file.information->media);
		const auto guard = gsl::finally([&] {
			if (!image || strictSize.isEmpty()) {
				return;
			}
			applied = true;
			file.path = QString();
			file.content = QByteArray();
			image->data = image->data.scaled(
				strictSize,
				Qt::IgnoreAspectRatio,
				Qt::SmoothTransformation);
		});
		if (!image || !image->modifications) {
			return;
		}
		applied = true;
		file.path = QString();
		file.content = QByteArray();
		const auto &scene = image->modifications.paint;
		if (composeAnimated && scene && scene->hasAnimatedResult()) {
			auto job = Editor::ComposeAnimatedJob(
				image->data,
				image->modifications);
			const auto still = std::get_if<Media::Encode::StillSource>(
				&job.source);
			const auto animated = (still && !still->music.empty())
				|| ranges::any_of(
					job.overlay,
					[](const Media::Encode::Layer &layer) {
						const auto entity
							= std::get_if<Media::Encode::AnimatedEntity>(
								&layer);
						return entity && (!entity->bytes.isEmpty()
							|| !entity->path.isEmpty());
					});
			if (animated) {
				file.animationJob = std::make_shared<Media::Encode::Job>(
					std::move(job));
			}
		}
		image->data = Editor::ImageModified(
			std::move(image->data),
			image->modifications);
		if (file.animationJob) {
			auto &ids = file.animationJob->attachedStickerIds;
			for (const auto &document : ExtractStickersFromScene(*scene)) {
				ids.push_back(document->id);
			}
			image->modifications = Editor::PhotoModifications();
		}
	};
	for (auto &file : list.files) {
		apply(file);
		if (const auto cover = file.videoCover.get()) {
			const auto video = file.information
				? std::get_if<Ui::PreparedFileInformation::Video>(
					&file.information->media)
				: nullptr;
			apply(*cover, video ? video->thumbnail.size() : QSize());
		}
	}
	return applied;
}

} // namespace Storage

