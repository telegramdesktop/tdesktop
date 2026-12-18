/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "storage/localimageloader.h"

#include "api/api_sending.h"
#include "api/api_text_entities.h"
#include "base/random.h"
#include "base/unixtime.h"
#include "boxes/abstract_box.h"
#include "boxes/premium_limits_box.h"
#include "boxes/send_files_box.h"
#include "core/application.h"
#include "core/core_settings.h"
#include "core/file_utilities.h"
#include "core/mime_type.h"
#include "data/data_document.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "editor/video/video_editor_common.h"
#include "history/history.h"
#include "history/history_item.h"
#include "lang/lang_keys.h"
#include "lottie/lottie_animation.h"
#include "main/main_session.h"
#include "mainwidget.h"
#include "media/audio/media_audio.h"
#include "media/clip/media_clip_reader.h"
#include "media/media_video_encode.h"
#include "media/media_video_frames.h"
#include "secret_chats/secret_chats_encryption.h"
#include "secret_chats/secret_chats_media.h"
#include "storage/file_download.h"
#include "storage/file_upload_prepare.h"
#include "storage/storage_folder_archive.h"
#include "storage/storage_media_prepare.h"
#include "ui/boxes/confirm_box.h"
#include "ui/chat/attach/attach_prepare.h"
#include "ui/image/image_prepare.h"
#include "window/themes/window_theme_preview.h"

#include <QtCore/QBuffer>
#include <QtGui/QImageWriter>

namespace {

constexpr auto kThumbnailQuality = 87;
constexpr auto kThumbnailSize = 320;
constexpr auto kPhotoUploadPartSize = 32 * 1024;
constexpr auto kRecompressAfterBpp = 4;

using Ui::ValidateThumbDimensions;

struct PreparedFileThumbnail {
	uint64 id = 0;
	QString name;
	QImage image;
	QByteArray bytes;
	MTPPhotoSize mtpSize = MTP_photoSizeEmpty(MTP_string());
};

[[nodiscard]] PreparedFileThumbnail PrepareFileThumbnail(QImage &&original) {
	const auto width = original.width();
	const auto height = original.height();
	if (!ValidateThumbDimensions(width, height)) {
		return {};
	}
	auto result = PreparedFileThumbnail();
	result.id = base::RandomValue<uint64>();
	const auto scaled = (width > kThumbnailSize || height > kThumbnailSize);
	const auto scaledWidth = [&] {
		return (width > height)
			? kThumbnailSize
			: int(base::SafeRound(kThumbnailSize * width / float64(height)));
	};
	const auto scaledHeight = [&] {
		return (width > height)
			? int(base::SafeRound(kThumbnailSize * height / float64(width)))
			: kThumbnailSize;
	};
	result.image = scaled
		? original.scaled(
			scaledWidth(),
			scaledHeight(),
			Qt::IgnoreAspectRatio,
			Qt::SmoothTransformation)
		: std::move(original);
	result.mtpSize = MTP_photoSize(
		MTP_string(),
		MTP_int(result.image.width()),
		MTP_int(result.image.height()),
		MTP_int(0));
	return result;
}

[[nodiscard]] bool FileThumbnailUploadRequired(
		const QString &filemime,
		int64 filesize) {
	constexpr auto kThumbnailUploadBySize = 5 * int64(1024 * 1024);
	const auto kThumbnailKnownMimes = {
		"image/jpeg",
		"image/gif",
		"image/png",
		"image/webp",
		"video/mp4",
	};
	return (filesize > kThumbnailUploadBySize)
		|| (ranges::find(kThumbnailKnownMimes, filemime.toLower())
			== end(kThumbnailKnownMimes));
}

[[nodiscard]] QString Mp4FileName(const QString &name) {
	const auto dot = name.lastIndexOf('.');
	return ((dot > 0) ? name.mid(0, dot) : name) + u".mp4"_q;
}

[[nodiscard]] PreparedFileThumbnail FinalizeFileThumbnail(
		PreparedFileThumbnail &&prepared,
		const QString &filemime,
		int64 filesize,
		bool isSticker) {
	prepared.name = isSticker ? u"thumb.webp"_q : u"thumb.jpg"_q;
	if (FileThumbnailUploadRequired(filemime, filesize)) {
		const auto format = isSticker ? "WEBP" : "JPG";
		auto buffer = QBuffer(&prepared.bytes);
		prepared.image.save(&buffer, format, kThumbnailQuality);
	}
	return std::move(prepared);
}

[[nodiscard]] auto FindAlbumItem(
		std::vector<SendingAlbum::Item> &items,
		not_null<HistoryItem*> item) {
	const auto result = ranges::find(
		items,
		item->fullId(),
		&SendingAlbum::Item::msgId);

	Ensures(result != end(items));
	return result;
}

[[nodiscard]] MTPInputSingleMedia PrepareAlbumItemMedia(
		not_null<HistoryItem*> item,
		const MTPInputMedia &media,
		uint64 randomId) {
	auto caption = item->originalText();
	TextUtilities::Trim(caption);
	auto sentEntities = Api::EntitiesToMTP(
		&item->history()->session(),
		caption.entities,
		Api::ConvertOption::SkipLocal);
	const auto flags = !sentEntities.v.isEmpty()
		? MTPDinputSingleMedia::Flag::f_entities
		: MTPDinputSingleMedia::Flag(0);

	return MTP_inputSingleMedia(
		MTP_flags(flags),
		media,
		MTP_long(randomId),
		MTP_string(caption.text),
		sentEntities);
}

[[nodiscard]] QByteArray ComputePhotoJpegBytes(
		const QImage &full,
		const QByteArray &bytes,
		const QByteArray &format,
		bool secret) {
	if (secret) {
		return SecretChats::EncodePhotoJpeg(full, 87, true);
	}
	if (!bytes.isEmpty()
		&& (bytes.size()
			<= full.width() * full.height() * kRecompressAfterBpp / 8)
		&& (format == u"jpeg"_q)) {
		if (!Images::IsProgressiveJpeg(bytes)) {
			if (const auto result = Images::MakeProgressiveJpeg(bytes)
				; !result.isEmpty()) {
				return result;
			}
		} else {
			return bytes;
		}
	}

	auto result = QByteArray();
	QBuffer buffer(&result);
	QImageWriter writer(&buffer, "JPEG");
	writer.setQuality(87);
	writer.setProgressiveScanWrite(true);
	writer.write(full);
	buffer.close();

	return result;
}

} // namespace

int PhotoSideLimit(bool large) {
	return large ? 2560 : 1280;
}

int PhotoSideLimit() {
	return PhotoSideLimit(
		Core::App().settings().sendFilesWay().sendLargePhotos());
}

TaskQueue::TaskQueue(crl::time stopTimeoutMs) {
	if (stopTimeoutMs > 0) {
		_stopTimer = new QTimer(this);
		connect(_stopTimer, SIGNAL(timeout()), this, SLOT(stop()));
		_stopTimer->setSingleShot(true);
		_stopTimer->setInterval(int(stopTimeoutMs));
	}
}

TaskId TaskQueue::addTask(std::unique_ptr<Task> &&task) {
	const auto result = task->id();
	{
		QMutexLocker lock(&_tasksToProcessMutex);
		_tasksToProcess.push_back(std::move(task));
	}

	wakeThread();

	return result;
}

void TaskQueue::addTasks(std::vector<std::unique_ptr<Task>> &&tasks) {
	{
		QMutexLocker lock(&_tasksToProcessMutex);
		for (auto &task : tasks) {
			_tasksToProcess.push_back(std::move(task));
		}
	}

	wakeThread();
}

void TaskQueue::wakeThread() {
	if (!_thread) {
		_thread = new QThread();

		_worker = new TaskQueueWorker(this);
		_worker->moveToThread(_thread);

		connect(this, SIGNAL(taskAdded()), _worker, SLOT(onTaskAdded()));
		connect(_worker, SIGNAL(taskProcessed()), this, SLOT(onTaskProcessed()));

		_thread->start();
	}
	if (_stopTimer) _stopTimer->stop();
	taskAdded();
}

void TaskQueue::cancelTask(TaskId id) {
	const auto removeFrom = [&](std::deque<std::unique_ptr<Task>> &queue) {
		const auto proj = [](const std::unique_ptr<Task> &task) {
			return task->id();
		};
		auto i = ranges::find(queue, id, proj);
		if (i != queue.end()) {
			queue.erase(i);
		}
	};
	{
		QMutexLocker lock(&_tasksToProcessMutex);
		removeFrom(_tasksToProcess);
		if (_taskInProcessId == id) {
			_taskInProcessId = TaskId();
		}
	}
	QMutexLocker lock(&_tasksToFinishMutex);
	removeFrom(_tasksToFinish);
}

void TaskQueue::onTaskProcessed() {
	do {
		auto task = std::unique_ptr<Task>();
		{
			QMutexLocker lock(&_tasksToFinishMutex);
			if (_tasksToFinish.empty()) break;
			task = std::move(_tasksToFinish.front());
			_tasksToFinish.pop_front();
		}
		task->finish();
	} while (true);

	if (_stopTimer) {
		QMutexLocker lock(&_tasksToProcessMutex);
		if (_tasksToProcess.empty() && !_taskInProcessId) {
			_stopTimer->start();
		}
	}
}

void TaskQueue::stop() {
	if (_thread) {
		_thread->requestInterruption();
		_thread->quit();
		DEBUG_LOG(("Waiting for taskThread to finish"));
		_thread->wait();
		delete base::take(_worker);
		delete base::take(_thread);
	}
	_tasksToProcess.clear();
	_tasksToFinish.clear();
	_taskInProcessId = TaskId();
}

TaskQueue::~TaskQueue() {
	stop();
	delete _stopTimer;
}

void TaskQueueWorker::onTaskAdded() {
	if (_inTaskAdded) return;
	_inTaskAdded = true;

	do {
		auto task = std::unique_ptr<Task>();
		{
			QMutexLocker lock(&_queue->_tasksToProcessMutex);
			if (!_queue->_tasksToProcess.empty()) {
				task = std::move(_queue->_tasksToProcess.front());
				_queue->_tasksToProcess.pop_front();
				_queue->_taskInProcessId = task->id();
			}
		}

		if (task) {
			task->process();
			bool emitTaskProcessed = false;
			{
				QMutexLocker lockToProcess(&_queue->_tasksToProcessMutex);
				if (_queue->_taskInProcessId == task->id()) {
					_queue->_taskInProcessId = TaskId();

					QMutexLocker lockToFinish(&_queue->_tasksToFinishMutex);
					emitTaskProcessed = _queue->_tasksToFinish.empty();
					_queue->_tasksToFinish.push_back(std::move(task));
				}
			}
			if (emitTaskProcessed) {
				taskProcessed();
			}
		} else {
			break;
		}
		QCoreApplication::processEvents();
	} while (!thread()->isInterruptionRequested());

	_inTaskAdded = false;
	// A nested processEvents() may have consumed stop()'s quit().
	if (thread()->isInterruptionRequested()) {
		thread()->quit();
	}
}

SendingAlbum::SendingAlbum() : groupId(base::RandomValue<uint64>()) {
}

bool SendingAlbum::preparedMusicBatching() const {
	return musicPreparedBatching;
}

bool SendingAlbum::preparedMusicReady() const {
	return preparedMusicBatching()
		&& !items.empty()
		&& ranges::all_of(items, [](const Item &item) {
			return item.prepared != nullptr;
		});
}

std::shared_ptr<FilePrepareResult> SendingAlbum::preparedMusicSample() const {
	const auto it = ranges::find_if(items, [](const Item &item) {
		return item.prepared != nullptr;
	});
	return (it == end(items)) ? nullptr : it->prepared;
}

std::vector<std::shared_ptr<FilePrepareResult>> SendingAlbum::takePreparedMusic() {
	auto result = std::vector<std::shared_ptr<FilePrepareResult>>();
	if (!preparedMusicReady()) {
		return result;
	}
	result.reserve(items.size());
	for (auto &item : items) {
		result.push_back(std::move(item.prepared));
	}
	return result;
}

void SendingAlbum::fillMedia(
		not_null<HistoryItem*> item,
		const MTPInputMedia &media,
		uint64 randomId) {
	const auto i = FindAlbumItem(items, item);
	Assert(!i->media);

	i->randomId = randomId;
	i->media = PrepareAlbumItemMedia(item, media, randomId);
}

void SendingAlbum::refreshMediaCaption(not_null<HistoryItem*> item) {
	const auto i = FindAlbumItem(items, item);
	if (!i->media) {
		return;
	}
	i->media = i->media->match([&](const MTPDinputSingleMedia &data) {
		return PrepareAlbumItemMedia(
			item,
			data.vmedia(),
			data.vrandom_id().v);
	});
}

void SendingAlbum::removeItem(not_null<HistoryItem*> item) {
	const auto localId = item->fullId();
	const auto i = ranges::find(items, localId, &Item::msgId);
	const auto moveCaption = (items.size() > 1) && (i == begin(items));
	Assert(i != end(items));
	items.erase(i);
	if (moveCaption) {
		auto caption = item->originalText();
		const auto firstId = items.front().msgId;
		if (const auto first = item->history()->owner().message(firstId)) {
			// We don't need to finishEdition() here, because the whole
			// album will be rebuilt after one item was removed from it.
			auto firstCaption = first->originalText();
			first->setText(firstCaption.text.isEmpty()
				? std::move(caption)
				: firstCaption.append('\n').append(std::move(caption)));
			refreshMediaCaption(first);
		}
	}
}

void SendingAlbum::removeTask(TaskId taskId) {
	const auto i = ranges::find(items, taskId, &Item::taskId);
	Assert(i != end(items));
	items.erase(i);
}

SendingAlbum::Item::Item(TaskId taskId)
: taskId(taskId) {
}

FilePrepareResult::~FilePrepareResult() {
	if (!transcodedTempPath.isEmpty()) {
		QFile::remove(transcodedTempPath);
	}
}

FilePrepareResult::FilePrepareResult(FilePrepareDescriptor &&descriptor)
: taskId(descriptor.taskId)
, id(descriptor.id)
, to(std::move(descriptor.to))
, album(std::move(descriptor.album))
, type(descriptor.type)
, caption(std::move(descriptor.caption))
, spoiler(descriptor.spoiler) {
}

void FilePrepareResult::setFileData(const QByteArray &filedata) {
	if (filedata.isEmpty()) {
		partssize = 0;
	} else {
		partssize = filedata.size();
		fileparts.reserve(
			(partssize + kPhotoUploadPartSize - 1) / kPhotoUploadPartSize);
		for (int32 i = 0, part = 0; i < partssize; i += kPhotoUploadPartSize, ++part) {
			fileparts.push_back(filedata.mid(i, kPhotoUploadPartSize));
		}
		filemd5.resize(32);
		hashMd5Hex(filedata.constData(), filedata.size(), filemd5.data());
	}
}

void FilePrepareResult::setThumbData(const QByteArray &thumbdata) {
	if (!thumbdata.isEmpty()) {
		thumbbytes = thumbdata;
		int32 size = thumbdata.size();
		thumbparts.reserve(
			(size + kPhotoUploadPartSize - 1) / kPhotoUploadPartSize);
		for (int32 i = 0, part = 0; i < size; i += kPhotoUploadPartSize, ++part) {
			thumbparts.push_back(thumbdata.mid(i, kPhotoUploadPartSize));
		}
		thumbmd5.resize(32);
		hashMd5Hex(thumbdata.constData(), thumbdata.size(), thumbmd5.data());
	}
}

std::shared_ptr<FilePrepareResult> MakePreparedFile(
		FilePrepareDescriptor &&descriptor) {
	return std::make_shared<FilePrepareResult>(std::move(descriptor));
}

FileLoadTask::FileLoadTask(Args &&args)
: _id(args.idOverride ? args.idOverride : base::RandomValue<uint64>())
, _session(args.session)
, _dcId(args.session->mainDcId())
, _to(std::move(args.to))
, _album(std::move(args.album))
, _filepath(std::move(args.filepath))
, _displayName(std::move(args.displayName))
, _content(std::move(args.content))
, _videoCover(std::move(args.videoCover))
, _information(std::move(args.information))
, _type(args.type)
, _caption(std::move(args.caption))
, _spoiler(args.spoiler)
, _forceFile(args.forceFile)
, _sendLargePhotos(args.sendLargePhotos)
, _animationJob(std::move(args.animationJob))
, _animationAsGif(args.animationAsGif)
, _archive(std::move(args.archive))
, _temporaryPath(std::move(args.temporaryPath)) {
	Expects(_to.options.scheduled
		|| _to.options.shortcutId
		|| !_to.replaceMediaOf
		|| IsServerMsgId(_to.replaceMediaOf));

	if (_information) {
		if (auto image = std::get_if<Ui::PreparedFileInformation::Image>(
				&_information->media)) {
			if (image->modifications.paint) {
				const auto documents = Storage::ExtractStickersFromScene(
					*image->modifications.paint);
				_attachedStickers = documents
					| ranges::views::transform(&DocumentData::mtpInput)
					| ranges::to_vector;
			}
		}
	}
}

FileLoadTask::FileLoadTask(VoiceArgs &&args)
: _id(base::RandomValue<uint64>())
, _session(args.session)
, _dcId(args.session->mainDcId())
, _to(std::move(args.to))
, _content(std::move(args.voice))
, _duration(args.duration)
, _waveform(std::move(args.waveform))
, _type(args.video ? SendMediaType::Round : SendMediaType::Audio)
, _videoSource(std::move(args.videoSource.trim))
, _shapes(std::move(args.videoSource.shapes))
, _transcription(std::move(args.transcription)) {
}

FileLoadTask::~FileLoadTask() = default;

auto FileLoadTask::ReadMediaInformation(
	const QString &filepath,
	const QByteArray &content,
	const QString &filemime)
-> std::unique_ptr<Ui::PreparedFileInformation> {
	auto result = std::make_unique<Ui::PreparedFileInformation>();
	result->filemime = filemime;

	if (CheckForSong(filepath, content, result)) {
		return result;
	} else if (CheckForVideo(filepath, content, result)) {
		return result;
	} else if (CheckForImage(filepath, content, result)) {
		return result;
	}
	return result;
}

template <typename Mimes, typename Extensions>
bool FileLoadTask::CheckMimeOrExtensions(
		const QString &filepath,
		const QString &filemime,
		Mimes &mimes,
		Extensions &extensions) {
	if (std::find(std::begin(mimes), std::end(mimes), filemime) != std::end(mimes)) {
		return true;
	}
	if (std::find_if(std::begin(extensions), std::end(extensions), [&filepath](auto &extension) {
		return filepath.endsWith(extension, Qt::CaseInsensitive);
	}) != std::end(extensions)) {
		return true;
	}
	return false;
}

bool FileLoadTask::CheckForSong(
		const QString &filepath,
		const QByteArray &content,
		std::unique_ptr<Ui::PreparedFileInformation> &result) {
	static const auto mimes = {
		u"audio/mp3"_q,
		u"audio/m4a"_q,
		u"audio/aac"_q,
		u"audio/ogg"_q,
		u"audio/flac"_q,
		u"audio/opus"_q,
	};
	static const auto extensions = {
		u".mp3"_q,
		u".m4a"_q,
		u".aac"_q,
		u".ogg"_q,
		u".flac"_q,
		u".opus"_q,
		u".oga"_q,
	};
	if (!filepath.isEmpty()
		&& !CheckMimeOrExtensions(
			filepath,
			result->filemime,
			mimes,
			extensions)) {
		return false;
	}

	auto media = v::get<Ui::PreparedFileInformation::Song>(
		Media::Player::PrepareForSending(filepath, content).media);
	if (media.duration < 0) {
		return false;
	}
	if (!ValidateThumbDimensions(media.cover.width(), media.cover.height())) {
		media.cover = QImage();
	}
	result->media = std::move(media);
	return true;
}

bool FileLoadTask::IsVideoFile(
		const QString &filepath,
		const QString &filemime) {
	static const auto mimes = {
		u"video/mp4"_q,
		u"video/quicktime"_q,
	};
	static const auto extensions = {
		u".mp4"_q,
		u".mov"_q,
		u".m4v"_q,
		u".webm"_q,
	};
	return CheckMimeOrExtensions(filepath, filemime, mimes, extensions);
}

bool FileLoadTask::CheckForVideo(
		const QString &filepath,
		const QByteArray &content,
		std::unique_ptr<Ui::PreparedFileInformation> &result) {
	if (!IsVideoFile(filepath, result->filemime)) {
		return false;
	}

	auto media = v::get<Ui::PreparedFileInformation::Video>(
		Media::Clip::PrepareForSending(filepath, content).media);
	if (media.duration < 0) {
		return false;
	}

	auto coverWidth = media.thumbnail.width();
	auto coverHeight = media.thumbnail.height();
	if (!ValidateThumbDimensions(coverWidth, coverHeight)) {
		return false;
	}

	if (filepath.endsWith(u".mp4"_q, Qt::CaseInsensitive)) {
		result->filemime = u"video/mp4"_q;
	}
	result->media = std::move(media);
	return true;
}

bool FileLoadTask::CheckForImage(
		const QString &filepath,
		const QByteArray &content,
		std::unique_ptr<Ui::PreparedFileInformation> &result) {
	auto read = [&] {
		if (filepath.endsWith(u".tgs"_q, Qt::CaseInsensitive)) {
			auto image = Lottie::ReadThumbnail(
				Lottie::ReadContent(content, filepath));
			const auto success = !image.isNull();
			if (success) {
				result->filemime = u"application/x-tgsticker"_q;
			}
			return Images::ReadResult{
				.image = std::move(image),
				.animated = success,
			};
		}
		return Images::Read({
			.path = filepath,
			.content = content,
			.returnContent = true,
		});
	}();
	return FillImageInformation(
		std::move(read.image),
		read.animated,
		result,
		std::move(read.content),
		std::move(read.format));
}

bool FileLoadTask::FillImageInformation(
		QImage &&image,
		bool animated,
		std::unique_ptr<Ui::PreparedFileInformation> &result,
		QByteArray content,
		QByteArray format) {
	Expects(result != nullptr);

	if (image.isNull()) {
		return false;
	}
	auto media = Ui::PreparedFileInformation::Image();
	media.data = std::move(image);
	media.bytes = std::move(content);
	media.format = std::move(format);
	media.animated = animated;
	result->media = media;
	return true;
}

void FileLoadTask::process(ProcessArgs &&args) {
	_result = MakePreparedFile({
		.taskId = id(),
		.id = _id,
		.to = _to,
		.caption = _caption,
		.spoiler = _spoiler,
		.album = _album,
	});
	_result->temporaryPath = _temporaryPath;
	_result->transcription = _transcription;
	if (const auto cover = _videoCover.get()) {
		cover->process();
		if (const auto &result = cover->peekResult()) {
			if (result->type == SendMediaType::Photo
				&& !result->fileparts.empty()) {
				_result->videoCover = result;
			}
		}
	}

	auto animationPreparing = false;
	if (_animationJob) {
		const auto still = _forceFile
			? nullptr
			: std::get_if<Media::Encode::StillSource>(&_animationJob->source);
		auto preview = QImage();
		if (_information) {
			const auto media = &_information->media;
			if (const auto image = std::get_if<
					Ui::PreparedFileInformation::Image>(media)) {
				preview = std::move(image->data);
			}
		}
		if (still && !still->base.isNull() && still->duration > 0) {
			if (preview.isNull()) {
				preview = still->base;
			} else if (preview.size() != still->base.size()) {
				preview = preview.scaled(
					still->base.size(),
					Qt::IgnoreAspectRatio,
					Qt::SmoothTransformation);
			}
			const auto gif = _animationAsGif && still->music.empty();
			auto information = std::make_unique<
				Ui::PreparedFileInformation>();
			information->filemime = "video/mp4";
			information->media = Ui::PreparedFileInformation::Video{
				.isGifv = gif,
				.supportsStreaming = true,
				.hasAudio = !still->music.empty(),
				.duration = still->duration,
				.thumbnail = std::move(preview),
				.modifications = { .gif = gif },
			};
			_information = std::move(information);
			_content = QByteArray();
			_filepath = QString();
			_type = SendMediaType::File;
			_displayName = u"animation.mp4"_q;
			_result->animationJob = _animationJob;
			animationPreparing = true;
		}
		_animationJob = nullptr;
	}

	QString filename, filemime;
	qint64 filesize = 0;
	QByteArray filedata;

	auto isAnimation = false;
	auto isSong = false;
	auto isVideo = false;
	auto isVoice = (_type == SendMediaType::Audio);
	auto isRound = (_type == SendMediaType::Round);
	auto isSticker = false;

	auto fullimage = QImage();
	auto fullimagebytes = QByteArray();
	auto fullimageformat = QByteArray();
	auto info = _filepath.isEmpty() ? QFileInfo() : QFileInfo(_filepath);
	if (isVoice && !_filepath.isEmpty()) {
		const auto media = info.isFile()
			? Media::Player::PrepareForSending(_filepath, {})
			: Ui::PreparedFileInformation();
		using Song = Ui::PreparedFileInformation::Song;
		const auto song = std::get_if<Song>(&media.media);
		if (!song || !song->isOggOpus) {
			_invalidVoiceFile = true;
			_result->filesize = -1;
			return;
		}
		_duration = song->duration;
		const auto location = Core::FileLocation(_filepath);
		_waveform = audioCountWaveform(location, {});
	}
	if (info.exists()) {
		if (info.isDir()) {
			_result->filesize = -1;
			return;
		}

		Assert(!isRound);

		filesize = info.size();
		filename = info.fileName();
		if (!_information) {
			_information = readMediaInformation(Core::MimeTypeForFile(info).name());
		}
		filemime = isVoice ? u"audio/ogg"_q : _information->filemime;
		if (auto image = std::get_if<Ui::PreparedFileInformation::Image>(
				&_information->media)) {
			fullimage = base::take(image->data);
			fullimagebytes = base::take(image->bytes);
			fullimageformat = base::take(image->format);
			if (!Core::IsMimeSticker(filemime)
				&& fullimageformat != u"jpeg"_q) {
				fullimage = Images::Opaque(std::move(fullimage));
				fullimagebytes = fullimageformat = QByteArray();
			}
			isAnimation = image->animated;
		}
	} else if (animationPreparing) {
		const auto video = std::get_if<Ui::PreparedFileInformation::Video>(
			&_information->media);
		const auto seconds = std::max(
			int64(video->duration / 1000),
			int64(1));
		filesize = seconds * 200'000;
		filename = filedialogDefaultName(
			u"animation"_q,
			u".mp4"_q,
			QString(),
			true);
		filemime = "video/mp4";
	} else if (_archive) {
		if (auto entries = Storage::GatherArchiveEntries(*_archive)) {
			filesize = Storage::ArchiveSizeEstimate(*entries);
			_result->archiveEntries
				= std::make_shared<Storage::ArchiveEntries>(
					std::move(*entries));
		}
		filename = _displayName.isEmpty()
			? u"Archive.zip"_q
			: _displayName;
		filemime = u"application/zip"_q;
		_result->archive = _archive;
	} else if (!_content.isEmpty()) {
		filesize = _content.size();
		if (isVoice) {
			filename = filedialogDefaultName(u"audio"_q, u".ogg"_q, QString(), true);
			filemime = "audio/ogg";
		} else if (isRound) {
			filename = filedialogDefaultName(u"round"_q, u".mp4"_q, QString(), true);
			filemime = "video/mp4";
		} else {
			if (_information) {
				if (auto image = std::get_if<Ui::PreparedFileInformation::Image>(
						&_information->media)) {
					fullimage = base::take(image->data);
					fullimagebytes = base::take(image->bytes);
					fullimageformat = base::take(image->format);
				}
			}
			const auto mimeType = Core::MimeTypeForData(_content);
			filemime = mimeType.name();
			if (!Core::IsMimeSticker(filemime)
				&& fullimageformat != u"jpeg"_q) {
				fullimage = Images::Opaque(std::move(fullimage));
				fullimagebytes = fullimageformat = QByteArray();
			}
			if (filemime == "image/jpeg") {
				filename = filedialogDefaultName(u"photo"_q, u".jpg"_q, QString(), true);
			} else if (filemime == "image/png") {
				filename = filedialogDefaultName(u"image"_q, u".png"_q, QString(), true);
			} else {
				QString ext;
				QStringList patterns = mimeType.globPatterns();
				if (!patterns.isEmpty()) {
					ext = patterns.front().replace('*', QString());
				}
				filename = filedialogDefaultName(u"file"_q, ext, QString(), true);
			}
		}
	} else {
		if (_information) {
			if (auto image = std::get_if<Ui::PreparedFileInformation::Image>(
					&_information->media)) {
				fullimage = base::take(image->data);
				fullimagebytes = base::take(image->bytes);
				fullimageformat = base::take(image->format);
			}
		}
		if (!fullimage.isNull() && fullimage.width() > 0) {
			if (_type == SendMediaType::Photo) {
				if (ValidateThumbDimensions(fullimage.width(), fullimage.height())) {
					filesize = -1; // Fill later.
					filemime = Core::MimeTypeForName("image/jpeg").name();
					filename = filedialogDefaultName(u"image"_q, u".jpg"_q, QString(), true);
				} else {
					_type = SendMediaType::File;
				}
			}
			if (_type == SendMediaType::File) {
				filemime = Core::MimeTypeForName("image/png").name();
				filename = filedialogDefaultName(u"image"_q, u".png"_q, QString(), true);
				{
					QBuffer buffer(&_content);
					fullimage.save(&buffer, "PNG");
				}
				filesize = _content.size();
			}
			fullimage = Images::Opaque(std::move(fullimage));
			fullimagebytes = fullimageformat = QByteArray();
		}
	}
	_result->filesize = std::min(
		filesize,
		qint64(std::numeric_limits<uint32>::max()));

	if (!filesize || filesize > kFileSizePremiumLimit) {
		return;
	}

	PreparedPhotoThumbs photoThumbs;
	QVector<MTPPhotoSize> photoSizes;
	QImage goodThumbnail;
	QByteArray goodThumbnailBytes;

	auto attributes = QVector<MTPDocumentAttribute>(
		1,
		MTP_documentAttributeFilename(MTP_string(_displayName.isEmpty()
			? filename
			: _displayName)));

	auto thumbnail = PreparedFileThumbnail();

	auto photo = MTP_photoEmpty(MTP_long(0));
	auto document = MTP_documentEmpty(MTP_long(0));

	if (isRound) {
		_result->videoSource = _videoSource;
		_information = readMediaInformation(u"video/mp4"_q);
		if (auto video = std::get_if<Ui::PreparedFileInformation::Video>(
			&_information->media)) {
			isVideo = true;
			auto coverWidth = video->thumbnail.width();
			auto coverHeight = video->thumbnail.height();
			if (video->isGifv && !_album) {
				attributes.push_back(MTP_documentAttributeAnimated());
			}
			auto flags = MTPDdocumentAttributeVideo::Flags(
				MTPDdocumentAttributeVideo::Flag::f_round_message);
			if (video->supportsStreaming) {
				flags |= MTPDdocumentAttributeVideo::Flag::f_supports_streaming;
			}
			if (_videoSource) {
				const auto duration = Media::Encode::TranscodedDuration(
					*_videoSource,
					video->duration);
				video->duration = duration;
				const auto target = Media::Encode::TranscodedSize(
					*_videoSource,
					video->thumbnail.size());
				if (_videoSource->from > 0) {
					video->thumbnail = Media::Video::ExtractFrame(
						_videoSource->path,
						_videoSource->bytes,
						_videoSource->from,
						QSize(),
						0,
						nullptr,
						_videoSource->till);
				}
				if (!target.isEmpty()) {
					coverWidth = target.width();
					coverHeight = target.height();
					if (!video->thumbnail.isNull()) {
						video->thumbnail = base::take(video->thumbnail)
							.scaled(
								target,
								Qt::IgnoreAspectRatio,
								Qt::SmoothTransformation);
					}
				}
			}
			const auto shapes = _videoSource
				? Data::CutVideoMessageShapes(
					_shapes,
					_videoSource->from,
					_videoSource->till)
				: _shapes;
			const auto metadata = Data::SerializeVideoMessageShapes(
				Data::VideoMessageShapeEvents(
					shapes,
					Media::Encode::kRoundVideoTimescale / 1000));
			if (metadata) {
				flags |= MTPDdocumentAttributeVideo::Flag::f_display_metadata;
			}
			const auto realSeconds = video->duration / 1000.;
			attributes.push_back(MTP_documentAttributeVideo(
				MTP_flags(flags),
				MTP_double(realSeconds),
				MTP_int(coverWidth),
				MTP_int(coverHeight),
				MTPint(), // preload_prefix_size
				MTPdouble(), // video_start_ts
				MTPstring(), // video_codec
				metadata.value_or(MTPVideoMessageDisplayMetadata())));

			if (args.generateGoodThumbnail) {
				goodThumbnail = video->thumbnail;
				{
					QBuffer buffer(&goodThumbnailBytes);
					goodThumbnail.save(&buffer, "JPG", kThumbnailQuality);
				}
			}
			thumbnail = PrepareFileThumbnail(std::move(video->thumbnail));
		}
	} else if (!isVoice) {
		if (!_information) {
			_information = readMediaInformation(filemime);
			filemime = _information->filemime;
		}
		if (auto song = std::get_if<Ui::PreparedFileInformation::Song>(
				&_information->media)) {
			isSong = true;
			const auto seconds = song->duration / 1000;
			auto flags = MTPDdocumentAttributeAudio::Flag::f_title | MTPDdocumentAttributeAudio::Flag::f_performer;
			attributes.push_back(MTP_documentAttributeAudio(MTP_flags(flags), MTP_int(seconds), MTP_string(song->title), MTP_string(song->performer), MTPstring()));
			thumbnail = PrepareFileThumbnail(std::move(song->cover));
		} else if (auto video = std::get_if<Ui::PreparedFileInformation::Video>(
				&_information->media)) {
			isVideo = true;
			const auto from = video->modifications.from;
			const auto till = Editor::CutTill(
				video->modifications.till,
				video->duration);
			const auto cut = [&](crl::time time) {
				return till
					? (time < from || time >= till)
					: (time >= 0 && time < from);
			};
			if (video->thumbnailPending || cut(video->thumbnailTime)) {
				auto taken = crl::time(0);
				auto frame = Media::Video::ExtractFrame(
					_filepath,
					_content,
					video->modifications.cover,
					video->thumbnail.size(),
					till,
					&taken);
				if (!frame.isNull() && !cut(taken)) {
					video->thumbnail = std::move(frame);
					video->thumbnailTime = taken;
				}
			}
			auto coverWidth = video->thumbnail.width();
			auto coverHeight = video->thumbnail.height();
			auto realSeconds = video->duration / 1000.;
			const auto gif = video->modifications.gif && !_forceFile;
			// WHY: a soundless source sent as a video gets a silent track
			// added, so the server still has to be told it has no sound.
			const auto silent = gif || !video->hasAudio;
			const auto convert = !video->isWebmSticker
				&& Editor::VideoNeedsConversion(filemime, filesize, gif);
			if (args.allowVideoTranscode
				&& !_forceFile
				&& !video->thumbnail.isNull()
				&& (convert
					|| Editor::VideoEdited(
						video->modifications,
						video->thumbnail.size(),
						video->duration,
						video->hasAudio,
						filesize))) {
				auto source = Editor::ComposeVideoSource(
					_filepath,
					video->modifications,
					{},
					false);
				source.bytes = _filepath.isEmpty() ? _content : QByteArray();
				// Zero for a full length, a late track has pictures past it.
				source.till = till;
				const auto target = Media::Encode::TranscodedSize(
					source,
					video->thumbnail.size());
				if (!target.isEmpty()) {
					const auto duration = Media::Encode::TranscodedDuration(
						source,
						video->duration);
					coverWidth = target.width();
					coverHeight = target.height();
					realSeconds = duration / 1000.;
					if (cut(video->thumbnailTime)) {
						_result->filesize = -1;
						return;
					}
					video->thumbnail = Editor::ImageModified(
						base::take(video->thumbnail),
						video->modifications.geometry
					).scaled(
						target,
						Qt::IgnoreAspectRatio,
						Qt::SmoothTransformation);
					_result->videoCoverOffset = std::clamp(
						video->modifications.cover
							- video->modifications.from,
						crl::time(0),
						duration);
					_result->videoSource = std::make_shared<
						Media::Encode::VideoSource>(std::move(source));

					filemime = u"video/mp4"_q;
					filename = Mp4FileName(filename);
					if (!_displayName.isEmpty()) {
						_displayName = Mp4FileName(_displayName);
					}
					attributes[0] = MTP_documentAttributeFilename(
						MTP_string(_displayName.isEmpty()
							? filename
							: _displayName));
					video->supportsStreaming = true;
				}
			}
			if (!_forceFile && !_result->videoSource) {
				_result->videoCoverOffset = std::clamp(
					video->modifications.cover,
					crl::time(0),
					video->duration);
			}
			if (!_forceFile) {
				if (gif && !_album && (filemime == u"video/mp4"_q)) {
					attributes.push_back(MTP_documentAttributeAnimated());
				}
				auto flags = MTPDdocumentAttributeVideo::Flags(0);
				if (video->supportsStreaming) {
					flags |= MTPDdocumentAttributeVideo::Flag::f_supports_streaming;
				}
				if (silent) {
					flags |= MTPDdocumentAttributeVideo::Flag::f_nosound;
				}
				const auto startTs = _result->videoCoverOffset;
				if (startTs > 0) {
					using Flag = MTPDdocumentAttributeVideo::Flag;
					flags |= Flag::f_video_start_ts;
				}
				attributes.push_back(MTP_documentAttributeVideo(
					MTP_flags(flags),
					MTP_double(realSeconds),
					MTP_int(coverWidth),
					MTP_int(coverHeight),
					MTPint(),
					MTP_double(startTs / 1000.),
					MTPstring(),
					MTPVideoMessageDisplayMetadata()));
			}

			if (args.generateGoodThumbnail) {
				goodThumbnail = video->thumbnail;
				{
					QBuffer buffer(&goodThumbnailBytes);
					goodThumbnail.save(&buffer, "JPG", kThumbnailQuality);
				}
			}
			thumbnail = PrepareFileThumbnail(std::move(video->thumbnail));
		} else if (filemime == u"application/x-tdesktop-theme"_q
			|| filemime == u"application/x-tgtheme-tdesktop"_q) {
			goodThumbnail = Window::Theme::GeneratePreview(_content, _filepath);
			if (!goodThumbnail.isNull()) {
				QBuffer buffer(&goodThumbnailBytes);
				goodThumbnail.save(&buffer, "JPG", kThumbnailQuality);

				thumbnail = PrepareFileThumbnail(base::duplicate(goodThumbnail));
			}
		}
	}

	if (!fullimage.isNull() && fullimage.width() > 0 && !isSong && !isVideo && !isVoice && !isRound) {
		auto w = fullimage.width(), h = fullimage.height();
		attributes.push_back(MTP_documentAttributeImageSize(MTP_int(w), MTP_int(h)));

		if (ValidateThumbDimensions(w, h)) {
			isSticker = Core::IsMimeSticker(filemime)
				&& (filesize < Storage::kMaxStickerBytesSize)
				&& (Core::IsMimeStickerAnimated(filemime)
					|| (_type == SendMediaType::File
						&& GoodStickerDimensions(w, h)));
			if (isSticker) {
				attributes.push_back(MTP_documentAttributeSticker(
					MTP_flags(0),
					MTP_string(),
					MTP_inputStickerSetEmpty(),
					MTPMaskCoords()));
				if (isAnimation && args.generateGoodThumbnail) {
					goodThumbnail = fullimage;
					{
						QBuffer buffer(&goodThumbnailBytes);
						goodThumbnail.save(&buffer, "WEBP", kThumbnailQuality);
					}
				}
			} else if (isAnimation) {
				attributes.push_back(MTP_documentAttributeAnimated());
			} else if (filemime.startsWith(u"image/"_q)
				&& _type != SendMediaType::File) {
				if (Core::IsMimeSticker(filemime)) {
					fullimage = Images::Opaque(std::move(fullimage));
				}
				auto medium = (w > 320 || h > 320) ? fullimage.scaled(320, 320, Qt::KeepAspectRatio, Qt::SmoothTransformation) : fullimage;

				const auto limit = PhotoSideLimit(_sendLargePhotos);
				const auto downscaled = (w > limit || h > limit);
				auto full = downscaled ? fullimage.scaled(limit, limit, Qt::KeepAspectRatio, Qt::SmoothTransformation) : fullimage;
				if (downscaled) {
					fullimagebytes = fullimageformat = QByteArray();
				}
				filedata = ComputePhotoJpegBytes(
					full,
					fullimagebytes,
					fullimageformat,
					peerIsSecretChat(_to.peer));

				photoThumbs.emplace('m', PreparedPhotoThumb{ .image = medium });
				photoSizes.push_back(MTP_photoSize(MTP_string("m"), MTP_int(medium.width()), MTP_int(medium.height()), MTP_int(0)));

				photoThumbs.emplace('y', PreparedPhotoThumb{
					.image = full,
					.bytes = filedata
				});
				photoSizes.push_back(MTP_photoSize(MTP_string("y"), MTP_int(full.width()), MTP_int(full.height()), MTP_int(0)));

				photo = MTP_photo(
					MTP_flags(0),
					MTP_long(_id),
					MTP_long(0),
					MTP_bytes(),
					MTP_int(base::unixtime::now()),
					MTP_vector<MTPPhotoSize>(photoSizes),
					MTPVector<MTPVideoSize>(),
					MTP_int(_dcId));

				if (filesize < 0) {
					filesize = _result->filesize = filedata.size();
				}
			}
			thumbnail = PrepareFileThumbnail(std::move(fullimage));
		}
	}
	if (peerIsSecretChat(_to.peer)
		&& Storage::NeedsUploadPreparation(*_result)) {
		Storage::PrepareSecretUploadContent(*_result);
		filesize = _result->filesize;
		if (filesize <= 0 || filesize > kFileSizePremiumLimit) {
			return;
		}
		_filepath = std::move(_result->filepath);
		_content = std::move(_result->content);
	}
	thumbnail = FinalizeFileThumbnail(
		std::move(thumbnail),
		filemime,
		filesize,
		isSticker);

	if (_type == SendMediaType::Photo && photoThumbs.empty()) {
		_type = SendMediaType::File;
	}

	if (isVoice) {
		const auto seconds = _duration / 1000;
		using Flag = MTPDdocumentAttributeAudio::Flag;
		const auto flags = Flag::f_voice
			| (_waveform.isEmpty() ? Flag() : Flag::f_waveform);
		attributes[0] = MTP_documentAttributeAudio(
			MTP_flags(flags),
			MTP_int(seconds),
			MTPstring(),
			MTPstring(),
			MTP_bytes(documentWaveformEncode5bit(_waveform)));
		attributes.resize(1);
		document = MTP_document(
			MTP_flags(0),
			MTP_long(_id),
			MTP_long(0),
			MTP_bytes(),
			MTP_int(base::unixtime::now()),
			MTP_string(filemime),
			MTP_long(filesize),
			MTP_vector<MTPPhotoSize>(1, thumbnail.mtpSize),
			MTPVector<MTPVideoSize>(),
			MTP_int(_dcId),
			MTP_vector<MTPDocumentAttribute>(attributes));
	} else if (_type != SendMediaType::Photo) {
		document = MTP_document(
			MTP_flags(0),
			MTP_long(_id),
			MTP_long(0),
			MTP_bytes(),
			MTP_int(base::unixtime::now()),
			MTP_string(filemime),
			MTP_long(filesize),
			MTP_vector<MTPPhotoSize>(1, thumbnail.mtpSize),
			MTPVector<MTPVideoSize>(),
			MTP_int(_dcId),
			MTP_vector<MTPDocumentAttribute>(attributes));
		_type = isRound ? SendMediaType::Round : SendMediaType::File;
	}

	_result->attachedStickers = std::move(_attachedStickers);

	_result->type = _type;
	_result->filepath = _filepath;
	if (_type != SendMediaType::Photo) {
		_result->content = _content;
	}

	_result->filename = filename;
	_result->filemime = filemime;
	_result->setFileData(filedata);

	_result->thumbId = thumbnail.id;
	_result->thumbname = thumbnail.name;
	_result->setThumbData(thumbnail.bytes);
	_result->thumb = std::move(thumbnail.image);

	_result->goodThumbnail = std::move(goodThumbnail);
	_result->goodThumbnailBytes = std::move(goodThumbnailBytes);

	_result->photo = photo;
	_result->document = document;
	_result->photoThumbs = photoThumbs;
	_result->forceFile = _forceFile;

	if (_type == SendMediaType::Photo) {
		SecretChats::WipeAndClear(fullimagebytes);
		SecretChats::WipeAndClear(_content);
	}
}

void FileLoadTask::finish() {
	const auto session = _session.get();
	if (!session) {
		return;
	}
	const auto premium = session->user()->isPremium();
	if (!_result || !_result->filesize || _result->filesize < 0) {
		Ui::show(
			Ui::MakeInformBox(_invalidVoiceFile
				? tr::lng_send_voice_file_failed(tr::now)
				: (_result && _result->archive)
				? tr::lng_folder_archive_failed(tr::now)
				: tr::lng_send_image_empty(tr::now, lt_name, _filepath)),
			Ui::LayerOption::KeepOther);
		removeFromAlbum();
	} else if (_result->filesize > kFileSizePremiumLimit
		|| (_result->filesize > kFileSizeLimit && !premium)) {
		Ui::show(
			Box(FileSizeLimitBox, session, _result->filesize, nullptr),
			Ui::LayerOption::KeepOther);
		removeFromAlbum();
	} else if (_album && _album->preparedMusicBatching()) {
		const auto it = ranges::find(_album->items, id(), &SendingAlbum::Item::taskId);
		Assert(it != _album->items.end());

		it->prepared = _result;
		if (_album->preparedMusicReady()) {
			Api::SendConfirmedFile(session, _result);
		}
	} else {
		if (const auto &job = _result->animationJob) {
			_result->attachedStickers = job->attachedStickerIds
				| ranges::views::transform([&](uint64 id) {
					return session->data().document(id)->mtpInput();
				})
				| ranges::to_vector;
		}
		Api::SendConfirmedFile(session, _result);
	}
}

const std::shared_ptr<FilePrepareResult> &FileLoadTask::peekResult() const {
	return _result;
}

std::unique_ptr<Ui::PreparedFileInformation> FileLoadTask::readMediaInformation(
		const QString &filemime) const {
	return ReadMediaInformation(_filepath, _content, filemime);
}

void FileLoadTask::removeFromAlbum() {
	if (!_album) {
		return;
	}
	const auto session = _session.get();
	_album->removeTask(id());
	if (session && _album->preparedMusicReady()) {
		if (const auto sample = _album->preparedMusicSample()) {
			Api::SendConfirmedFile(session, sample);
		}
	}
}
