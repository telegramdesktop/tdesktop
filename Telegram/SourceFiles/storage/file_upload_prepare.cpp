#include "storage/file_upload_prepare.h"

#include "media/media_video_encode.h"
#include "storage/file_download.h"
#include "storage/file_upload_secret.h"
#include "storage/localimageloader.h"

#include <QtCore/QFile>

namespace Storage {

bool NeedsUploadPreparation(const FilePrepareResult &file) {
	return file.animationJob || file.videoSource || file.archive;
}

PreparedUploadContent PrepareUploadContent(
		FilePrepareResult &file,
		int64 limit,
		Fn<bool(float64)> progress,
		Fn<QString()> reserveOutput) {
	if (const auto &job = file.animationJob) {
		auto result = Media::Encode::Run(
			Media::Encode::Job(*job),
			progress,
			reserveOutput);
		if (result.empty() && progress(0.)) {
			auto fallback = Media::Encode::Job(*job);
			fallback.overlay.erase(
				ranges::remove_if(fallback.overlay, [](const auto &layer) {
					return !std::get_if<QImage>(&layer);
				}),
				end(fallback.overlay));
			if (const auto still = std::get_if<Media::Encode::StillSource>(
					&fallback.source)) {
				still->music.clear();
			}
			result = Media::Encode::Run(
				std::move(fallback),
				progress,
				reserveOutput);
		}
		return { .bytes = std::move(result.bytes) };
	} else if (const auto &source = file.videoSource) {
		return {
			.path = Media::Encode::TranscodeVideo(
				*source,
				progress,
				reserveOutput).path,
		};
	} else if (const auto entries = base::take(file.archiveEntries)) {
		auto archive = WriteArchive(
			std::move(*entries),
			limit,
			progress,
			reserveOutput);
		return {
			.path = std::move(archive.path),
			.status = archive.status,
			.size = archive.size,
		};
	}
	return { .status = ArchiveWriteResult::Status::Failed };
}

void PrepareSecretUploadContent(FilePrepareResult &file) {
	auto reserved = std::shared_ptr<const QString>();
	auto prepared = PrepareUploadContent(
		file,
		kFileSizePremiumLimit,
		[](float64) { return true; },
		[&] {
			reserved = SecretFileUpload::ReservePrepared();
			return reserved ? *reserved : QString();
		});
	using Status = ArchiveWriteResult::Status;
	if (prepared.status != Status::Done) {
		file.filesize = (prepared.status == Status::TooLarge)
			? prepared.size
			: 0;
		return;
	}
	if (!prepared.path.isEmpty()) {
		auto output = QFile(prepared.path);
		if (!output.open(QIODevice::ReadOnly)) {
			file.filesize = 0;
			return;
		}
		file.filesize = output.size();
		if (file.filesize <= 0 || file.filesize > kFileSizePremiumLimit) {
			return;
		}
		if (file.filesize > kMaxFileInMemory) {
			file.temporaryPath = std::move(reserved);
			file.filepath = std::move(prepared.path);
			file.content.clear();
			file.videoSource.reset();
			file.animationJob.reset();
			file.archive.reset();
			return;
		}
		prepared.bytes = output.readAll();
		if (prepared.bytes.size() != file.filesize
			|| output.error() != QFileDevice::NoError
			|| !output.remove()) {
			file.filesize = 0;
			return;
		}
		file.temporaryPath.reset();
	}
	file.content = std::move(prepared.bytes);
	file.filesize = file.content.size();
	file.videoSource.reset();
	file.animationJob.reset();
	file.archive.reset();
}

} // namespace Storage
