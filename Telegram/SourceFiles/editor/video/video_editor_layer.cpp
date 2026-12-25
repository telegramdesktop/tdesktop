/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "editor/video/video_editor_layer.h"

#include "chat_helpers/compose/compose_show.h"
#include "core/file_utilities.h"
#include "data/data_session.h"
#include "editor/video/video_editor.h"
#include "editor/editor_layer_widget.h"
#include "editor/photo_editor_layer_widget.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "media/media_video_frames.h"
#include "storage/storage_media_prepare.h"
#include "ui/boxes/confirm_box.h"
#include "ui/chat/attach/attach_extensions.h"
#include "ui/chat/attach/attach_prepare.h"
#include "ui/image/image_prepare.h"
#include "window/window_controller.h"

#include <QtCore/QFileInfo>

namespace Editor {
namespace {

constexpr auto kMaxSideRatio = 10;

[[nodiscard]] bool AcceptableDimensions(QSize size) {
	return !size.isEmpty()
		&& (size.width() <= size.height() * kMaxSideRatio)
		&& (size.height() <= size.width() * kMaxSideRatio);
}

} // namespace

VideoEditorData ProfileVideoEditorData(EditorData data) {
	data.keepAspectRatio = true;
	if (!data.confirmVideo.isEmpty()) {
		data.confirm = data.confirmVideo;
	}
	auto hint = data.forOtherUser
		? tr::lng_profile_choose_frame_other(tr::now)
		: tr::lng_profile_choose_frame(tr::now);
	return {
		.editor = std::move(data),
		.hint = std::move(hint),
		.exactSize = QSize(kProfileVideoSide, kProfileVideoSide),
		.maxDuration = kProfileVideoMaxDuration,
		.minDuration = kProfileVideoMinDuration,
		.fpsLimit = kProfileVideoFps,
		.removeAudio = true,
		.transcodeAlways = true,
	};
}

void ShowVideoEditorLayer(
		not_null<QWidget*> parent,
		not_null<Window::Controller*> controller,
		VideoEditorDescriptor &&descriptor,
		Fn<void(VideoModifications)> &&done) {
	auto editor = base::make_unique_q<VideoEditor>(
		parent,
		std::move(descriptor));
	const auto raw = editor.get();
	auto layer = std::make_unique<LayerWidget>(
		parent,
		std::move(editor),
		[=] { raw->startPlayback(); });
	InitVideoEditorLayer(layer.get(), raw, std::move(done));
	controller->showLayer(std::move(layer), Ui::LayerOption::KeepOther);
}

void PrepareProfileVideo(
		not_null<QWidget*> parent,
		not_null<Window::Controller*> controller,
		EditorData data,
		const QString &path,
		not_null<uint64*> photoGeneration,
		Fn<void(ProfileMedia&&)> &&doneCallback) {
	const auto info = Media::Video::ReadFileInfo(path);
	if (!info.valid() || !AcceptableDimensions(info.dimensions)) {
		controller->show(Ui::MakeInformBox(tr::lng_bad_video()));
		return;
	}
	auto editorData = ProfileVideoEditorData(std::move(data));

	auto applyModifications = [=, done = std::move(doneCallback)](
			VideoModifications mods) mutable {
		const auto generation = ++*photoGeneration;
		crl::async([
			=,
			ready = crl::guard(parent, [=](QImage &&preview) mutable {
				if (generation != *photoGeneration) {
					return;
				} else if (preview.isNull()) {
					controller->show(Ui::MakeInformBox(tr::lng_bad_video()));
					return;
				}
				done({
					.image = std::move(preview),
					.video = std::make_shared<Media::Encode::VideoSource>(
						ComposeVideoSource(path, mods, editorData, true)),
				});
			})
		]() mutable {
			auto preview = ExtractCoverImage(
				path,
				QByteArray(),
				mods,
				info.dimensions,
				kProfileVideoSide);
			if (!preview.isNull()) {
				const auto side = kProfileVideoSide;
				preview = preview.scaled(
					side,
					side,
					Qt::KeepAspectRatio,
					Qt::SmoothTransformation);
			}
			crl::on_main([
				ready = std::move(ready),
				preview = std::move(preview)
			]() mutable {
				ready(std::move(preview));
			});
		});
	};

	ShowVideoEditorLayer(
		parent,
		controller,
		VideoEditorDescriptor{
			.path = path,
			.dimensions = info.dimensions,
			.duration = info.duration,
			.data = editorData,
		},
		crl::guard(parent, std::move(applyModifications)));
}

void PrepareProfileMediaFromFile(
		not_null<QWidget*> parent,
		not_null<Window::Controller*> controller,
		EditorData data,
		not_null<uint64*> photoGeneration,
		Fn<void(ProfileMedia&&)> &&doneCallback) {
	const auto callback = [=, done = std::move(doneCallback)](
			const FileDialog::OpenResult &result) mutable {
		if (result.paths.isEmpty() && result.remoteContent.isEmpty()) {
			return;
		}
		const auto path = result.paths.isEmpty()
			? QString()
			: result.paths.front();

		auto image = Images::Read({
			.path = path,
			.content = result.remoteContent,
			.forceOpaque = true,
		}).image;
		if (!image.isNull()) {
			auto photoDone = [done](QImage &&image) mutable {
				done({ .image = std::move(image) });
			};
			PrepareProfilePhoto(
				parent,
				controller,
				data,
				std::move(photoDone),
				std::move(image));
			return;
		}
		const auto byExtension = ranges::any_of(
			Ui::ImageExtensions(),
			[&](const QString &extension) {
				return path.endsWith(extension, Qt::CaseInsensitive);
			});
		if (path.isEmpty() || byExtension) {
			controller->show(Ui::MakeInformBox(tr::lng_bad_photo()));
			return;
		}
		PrepareProfileVideo(
			parent,
			controller,
			data,
			path,
			photoGeneration,
			std::move(done));
	};
	FileDialog::GetOpenPath(
		parent.get(),
		tr::lng_choose_image(tr::now),
		FileDialog::PhotoVideoFilesFilter(),
		crl::guard(parent, callback));
}

void OpenWithPreparedVideoFile(
		not_null<QWidget*> parent,
		std::shared_ptr<ChatHelpers::Show> show,
		not_null<Ui::PreparedList*> list,
		int index,
		int previewWidth,
		Fn<void(bool ok)> &&doneCallback,
		int sideLimit,
		bool allowGif) {
	using VideoInfo = Ui::PreparedFileInformation::Video;
	if (index < 0 || index >= int(list->files.size())) {
		doneCallback(false);
		return;
	}
	// List may change while frame is extracted, so entry is found by id.
	auto &entry = list->files[index];
	if (!entry.id) {
		entry.id = show->session().data().nextLocalMessageId().bare;
	}
	const auto fileId = entry.id;
	const auto lookupFile = [=]() -> Ui::PreparedFile* {
		const auto i = ranges::find(
			list->files,
			fileId,
			&Ui::PreparedFile::id);
		return (i != end(list->files)) ? &*i : nullptr;
	};
	const auto lookup = [=]() -> VideoInfo* {
		const auto file = lookupFile();
		return (file && file->information)
			? std::get_if<VideoInfo>(&file->information->media)
			: nullptr;
	};
	const auto file = &list->files[index];
	const auto video = lookup();
	if (!file->canEditVideo() || !video || video->thumbnail.isNull()) {
		doneCallback(false);
		return;
	}
	const auto path = file->path;
	const auto content = file->content;
	const auto sourceSize = path.isEmpty()
		? qint64(content.size())
		: (QFileInfo::exists(path) ? QFileInfo(path).size() : qint64(0));
	if (sourceSize <= 0) {
		show->showBox(Ui::MakeInformBox(
			tr::lng_send_image_empty(tr::now, lt_name, path)));
		doneCallback(false);
		return;
	}
	// Anything the server would not take as a video is re-encoded anyway.
	const auto &mime = file->information->filemime;
	const auto convertVideo = VideoNeedsConversion(mime, sourceSize, false);
	const auto convertGif = VideoNeedsConversion(mime, sourceSize, true);
	const auto dimensions = video->thumbnail.size();
	if (!AcceptableDimensions(dimensions)) {
		doneCallback(false);
		return;
	}

	const auto accepted = std::make_shared<bool>();
	// The editor layer outlives a closed box, which owns *list.
	auto callback = crl::guard(parent, [=](VideoModifications mods) {
		*accepted = true;
		const auto video = lookup();
		if (!video) {
			doneCallback(false);
			return;
		}
		const auto file = lookupFile();
		const auto was = CutTill(video->modifications.till, video->duration);
		const auto till = CutTill(mods.till, video->duration);
		const auto time = video->thumbnailTime;
		const auto widened = was && (!till || till > was);
		const auto resample = (video->modifications.cover != mods.cover)
			|| (till && (time < 0 || time >= till))
			|| (widened && (time < mods.cover || time >= was))
			|| (video->thumbnailPending && was != till);
		video->modifications = mods;
		if (!resample) {
			Storage::UpdateVideoDetails(*file, previewWidth, sideLimit);
			doneCallback(true);
			return;
		}
		video->thumbnailPending = true;
		const auto kept = video->thumbnail;
		const auto done = crl::guard(
			parent,
			[=](
				QImage &&frame,
				crl::time taken,
				Storage::VideoDetails &&details) {
				const auto video = lookup();
				if (!video) {
					doneCallback(false);
					return;
				}
				const auto file = lookupFile();
				if (video->modifications.cover == mods.cover
					&& video->modifications.till == mods.till) {
					if (!frame.isNull()) {
						video->thumbnail = std::move(frame);
						video->thumbnailTime = taken;
						video->thumbnailPending = false;
					}
					Storage::ApplyVideoDetails(
						*file,
						std::move(details));
				}
				doneCallback(true);
			});
		crl::async([=, temporary = file->temporaryPath] {
			auto taken = crl::time(0);
			auto frame = Media::Video::ExtractFrame(
				temporary ? *temporary : path,
				content,
				mods.cover,
				dimensions,
				till,
				&taken);
			auto details = Storage::ComputeVideoDetails(
				frame.isNull() ? kept : frame,
				mods.geometry,
				previewWidth,
				sideLimit);
			crl::on_main([
				=,
				frame = std::move(frame),
				details = std::move(details)
			]() mutable {
				done(std::move(frame), taken, std::move(details));
			});
		});
	});

	auto editor = base::make_unique_q<VideoEditor>(
		parent,
		VideoEditorDescriptor{
			.path = path,
			.content = content,
			.preview = video->thumbnail,
			.dimensions = dimensions,
			.duration = video->duration,
			.data = VideoEditorData{
				.allowQuality = true,
				.allowGif = allowGif,
				.transcodeAlways = convertVideo,
				.transcodeForGif = convertGif,
			},
			.initial = video->modifications,
		});
	const auto raw = editor.get();
	auto layer = std::make_unique<LayerWidget>(
		parent,
		std::move(editor),
		[=] { raw->startPlayback(); });
	InitVideoEditorLayer(layer.get(), raw, std::move(callback));
	QObject::connect(layer.get(), &QObject::destroyed, [=] {
		if (!*accepted) {
			doneCallback(false);
		}
	});
	show->showLayer(std::move(layer), Ui::LayerOption::KeepOther);
}

} // namespace Editor
