#include "storage/file_upload_secret.h"

#include "base/random.h"
#include "core/private_temp_directory.h"
#include "media/clip/media_clip_reader.h"
#include "platform/platform_file_utilities.h"
#include "storage/details/storage_secret_chat_keystore.h"
#include "storage/file_download.h"
#include "storage/localimageloader.h"
#include "storage/storage_secret_chat_context.h"
#include "ui/chat/attach/attach_prepare.h"

#include <QtCore/QCryptographicHash>
#include <QtCore/QDir>
#include <QtCore/QFileInfo>
#include <QtCore/QThread>

namespace Storage {
namespace {

using Lock = details::SecretChatStoreLock;
using SecretChats::Task;
using SecretChats::FileSecret;
using SecretChats::WipeAndClear;

const auto kPrefix = u"tdesktop_secret_send_"_q;
const auto kLockSuffix = u".lock"_q;
constexpr auto kPlaybackThumbSide = 320;
constexpr auto kBlockSize = int64(256 * 1024);
constexpr auto kPersistStepBytes = int64(512 * 1024);

void UpdatePreparedFileId(FilePrepareResult &file, uint64 id) {
	file.id = id;
	if (file.photo.type() == mtpc_photo) {
		const auto &data = file.photo.c_photo();
		file.photo = MTP_photo(
			MTP_flags(data.vflags().v),
			MTP_long(id),
			data.vaccess_hash(),
			data.vfile_reference(),
			data.vdate(),
			data.vsizes(),
			data.vvideo_sizes()
				? *data.vvideo_sizes()
				: MTPVector<MTPVideoSize>(),
			data.vdc_id());
	}
	if (file.document.type() == mtpc_document) {
		const auto &data = file.document.c_document();
		file.document = MTP_document(
			MTP_flags(data.vflags().v),
			MTP_long(id),
			data.vaccess_hash(),
			data.vfile_reference(),
			data.vdate(),
			data.vmime_type(),
			data.vsize(),
			data.vthumbs()
				? *data.vthumbs()
				: MTPVector<MTPPhotoSize>(),
			data.vvideo_thumbs()
				? *data.vvideo_thumbs()
				: MTPVector<MTPVideoSize>(),
			data.vdc_id(),
			data.vattributes());
	}
}

struct TemporaryFile {
	QString path;
	std::unique_ptr<Lock> lock;

	~TemporaryFile() {
		auto remove = [
			path = std::move(path),
			lock = std::move(lock)
		]() mutable {
			if (!path.isEmpty()) {
				QFile::remove(path);
				if (lock) {
					lock.reset();
					QFile::remove(path + kLockSuffix);
				}
			}
		};
		if (QThread::isMainThread()) {
			crl::async([
				remove = std::move(remove),
				release = SecretChatContext::HoldExit()
			]() mutable {
				remove();
				crl::on_main(std::move(release));
			});
		} else {
			remove();
		}
	}
};

[[nodiscard]] QString PreparationDirectory() {
	return QDir::temp().filePath(u"tdsecretprepare"_q);
}

[[nodiscard]] std::shared_ptr<TemporaryFile> ReserveFile(
		std::unique_ptr<QFile> *spool = nullptr,
		const QDir &directory = QDir::temp()) {
	const auto path = directory.filePath(
		kPrefix + QString::number(base::RandomValue<uint64>()));
	if (QFileInfo(path).exists() || QFileInfo(path).isSymLink()) {
		return nullptr;
	}
	auto lock = Lock::AcquirePath(path + kLockSuffix);
	if (!lock) {
		return nullptr;
	}
	auto file = std::make_unique<QFile>(path);
	file->moveToThread(nullptr);
	if (!file->open(
			QIODevice::ReadWrite | QIODevice::NewOnly,
			QFile::ReadOwner | QFile::WriteOwner)) {
		lock.reset();
		QFile::remove(path + kLockSuffix);
		return nullptr;
	}
	if (spool) {
		*spool = std::move(file);
	}
	auto result = std::make_shared<TemporaryFile>();
	result->path = path;
	result->lock = std::move(lock);
	return result;
}

struct Source {
	QString path;
	QByteArray content;
	std::vector<QByteArray> parts;
	std::shared_ptr<const QString> lifetime;
	int64 size = 0;
	bool photo = false;
	bool playback = false;
	bool needsThumb = false;
	SecretChats::UploadResumeContext resume;
	FnMut<void()> releaseTracked;

	~Source() {
		if (content.isDetached()) {
			WipeAndClear(content);
		}
		for (auto &part : parts) {
			if (part.isDetached()) {
				WipeAndClear(part);
			}
		}
		if (releaseTracked) {
			crl::on_main(std::move(releaseTracked));
		}
	}
};

struct Encrypted {
	QByteArray playback;
	QImage thumbnail;
	FileSecret secret;
	QByteArray content;
	std::vector<QByteArray> parts;
	QByteArray md5;
	QByteArray sourceSha256;
	int64 size = 0;
	uint64 resumedFileId = 0;
	int32 resumedPartSize = 0;
	int32 resumedParts = 0;
	bool resumed = false;

	~Encrypted() {
		WipeAndClear(playback);
		WipeAndClear(secret.key);
		WipeAndClear(secret.iv);
		WipeAndClear(sourceSha256);
	}
};

} // namespace

class SecretFileUpload::Worker final {
public:
	[[nodiscard]] std::shared_ptr<const QString> reserve();
	[[nodiscard]] std::unique_ptr<Encrypted> prepare(
		std::unique_ptr<Source> input,
		std::shared_ptr<std::atomic<bool>> cancelled);
	[[nodiscard]] QByteArray readPart(int64 offset, int size);
	void close();
	~Worker();

private:
	[[nodiscard]] bool spool(
		QFile &disk,
		const QByteArray &content,
		const FileSecret &secret,
		const std::atomic<bool> &cancelled,
		QByteArray *sourceSha256 = nullptr);
	std::shared_ptr<TemporaryFile> _temporary;
	std::unique_ptr<QFile> _encrypted;
	QString _lockPath;
	int64 _size = 0;

};

std::shared_ptr<const QString> SecretFileUpload::Worker::reserve() {
	const auto file = ReserveFile();
	return file
		? std::shared_ptr<const QString>(file, &file->path)
		: nullptr;
}

auto SecretFileUpload::Worker::prepare(
		std::unique_ptr<Source> input,
		std::shared_ptr<std::atomic<bool>> cancelled)
-> std::unique_ptr<Encrypted> {
	if (cancelled->load()) {
		return nullptr;
	}
	auto disk = QFile(input->path);
	auto &content = input->content;
	if (input->photo) {
		content.clear();
		auto size = int64(0);
		for (const auto &part : input->parts) {
			size += part.size();
		}
		if (size <= 0 || size > int64(128) * 1024 * 1024) {
			return nullptr;
		}
		content.reserve(size);
		for (auto &part : input->parts) {
			content.append(part);
			if (part.isDetached()) {
				WipeAndClear(part);
			}
		}
	} else if (content.isEmpty()) {
		if (input->path.isEmpty()
			|| !disk.open(QIODevice::ReadOnly)
			|| disk.size() <= 0
			|| disk.size() > kFileSizePremiumLimit
			|| (input->size > 0 && disk.size() != input->size)) {
			return nullptr;
		}
	}
	const auto size = disk.isOpen() ? disk.size() : content.size();
	if (size <= 0 || size > kFileSizePremiumLimit) {
		return nullptr;
	}
	auto result = std::make_unique<Encrypted>();
	auto checkpoint = std::optional<SecretChats::UploadResumeCheckpoint>();
	if (input->resume.valid() && !cancelled->load()) {
		SecretChats::SweepExpiredUploadResumeCheckpoints(
			input->resume.cachePath);
		if (!cancelled->load()) {
			checkpoint = SecretChats::LoadUploadResumeCheckpoint(
				input->resume);
		}
		if (checkpoint
			&& checkpoint->plaintextSize != size
			&& !cancelled->load()) {
			SecretChats::RemoveUploadResumeCheckpoint(
				input->resume.cachePath,
				input->resume.cacheKey,
				input->resume.sourcePath,
				input->resume.mediaType);
			checkpoint.reset();
		}
	}
	if (input->needsThumb) {
		auto info = ::Media::Clip::PrepareForSending(input->path, content);
		using Video = Ui::PreparedFileInformation::Video;
		if (const auto video = std::get_if<Video>(&info.media)) {
			const auto &image = video->thumbnail;
			result->thumbnail = (image.width() > kPlaybackThumbSide
					|| image.height() > kPlaybackThumbSide)
				? image.scaled(
					kPlaybackThumbSide,
					kPlaybackThumbSide,
					Qt::KeepAspectRatio,
					Qt::SmoothTransformation)
				: image;
		}
	}
	if (!input->photo && size > kMaxFileInMemory) {
		auto sha256 = QByteArray();
		const auto wantHash = input->resume.valid();
		if (checkpoint) {
			if (!spool(
					disk,
					content,
					checkpoint->secret,
					*cancelled,
					&sha256)) {
				return nullptr;
			}
			if (sha256 == checkpoint->sourceSha256) {
				result->secret = checkpoint->secret;
				result->resumed = true;
				result->resumedFileId = checkpoint->fileId;
				result->resumedPartSize = checkpoint->partSize;
				result->resumedParts = checkpoint->sentParts;
				result->sourceSha256 = std::move(sha256);
				result->size = _encrypted->size();
				return result;
			}
			close();
			if (!cancelled->load()) {
				SecretChats::RemoveUploadResumeCheckpoint(
					input->resume.cachePath,
					input->resume.cacheKey,
					input->resume.sourcePath,
					input->resume.mediaType);
			}
			checkpoint.reset();
			if (disk.isOpen() && !disk.seek(0)) {
				return nullptr;
			}
		}
		result->secret = SecretChats::GenerateFileSecret(size);
		if (!spool(
				disk,
				content,
				result->secret,
				*cancelled,
				wantHash ? &sha256 : nullptr)) {
			return nullptr;
		}
		result->sourceSha256 = std::move(sha256);
		result->size = _encrypted->size();
		return result;
	}
	if (disk.isOpen()) {
		content = disk.read(size);
		if (disk.error() != QFileDevice::NoError
			|| content.size() != size
			|| disk.size() != size) {
			return nullptr;
		}
	}
	if (cancelled->load()) {
		return nullptr;
	}
	if (input->resume.valid()) {
		result->sourceSha256 = QCryptographicHash::hash(
			content,
			QCryptographicHash::Sha256);
	}
	if (checkpoint && result->sourceSha256 == checkpoint->sourceSha256) {
		result->secret = checkpoint->secret;
		result->resumed = true;
		result->resumedFileId = checkpoint->fileId;
		result->resumedPartSize = checkpoint->partSize;
		result->resumedParts = checkpoint->sentParts;
	} else {
		if (checkpoint) {
			SecretChats::RemoveUploadResumeCheckpoint(
				input->resume.cachePath,
				input->resume.cacheKey,
				input->resume.sourcePath,
				input->resume.mediaType);
		}
		result->secret = SecretChats::GenerateFileSecret(size);
	}
	if (input->playback) {
		result->playback = content;
	}
	SecretChats::EncryptFileContentsInPlace(result->secret, content);
	result->size = content.size();
	if (input->photo) {
		auto split = FilePrepareResult({ .id = 0 });
		split.setFileData(content);
		result->parts = std::move(split.fileparts);
		result->md5 = std::move(split.filemd5);
	} else {
		result->content = std::move(content);
	}
	return result;
}

QByteArray SecretFileUpload::Worker::readPart(int64 offset, int size) {
	if (!_encrypted
		|| offset < 0
		|| size <= 0
		|| !Platform::File::IsUnmoved(*_encrypted)
		|| _encrypted->size() != _size
		|| offset >= _size
		|| !_encrypted->seek(offset)) {
		return {};
	}
	const auto length = std::min(int64(size), _size - offset);
	auto part = _encrypted->read(length);
	return (part.size() == length) ? std::move(part) : QByteArray();
}

void SecretFileUpload::Worker::close() {
	if (_encrypted) {
		Platform::File::CloseAndRemoveIfUnmoved(*_encrypted);
		_encrypted.reset();
		_temporary->path.clear();
		_temporary->lock.reset();
		QFile::remove(_lockPath);
		_temporary.reset();
	}
}

SecretFileUpload::Worker::~Worker() {
	close();
}

bool SecretFileUpload::Worker::spool(
		QFile &disk,
		const QByteArray &content,
		const FileSecret &secret,
		const std::atomic<bool> &cancelled,
		QByteArray *sourceSha256) {
	_temporary = ReserveFile(&_encrypted);
	if (!_temporary) {
		return false;
	}
	_lockPath = _temporary->path + kLockSuffix;
	auto crypt = SecretChats::FileEncryptor(secret);
	auto hasher = sourceSha256
		? std::make_unique<QCryptographicHash>(QCryptographicHash::Sha256)
		: nullptr;
	const auto size = secret.size;
	const auto modified = disk.isOpen()
		? QFileInfo(disk).lastModified()
		: QDateTime();
	for (auto offset = int64(0); offset < size; offset += kBlockSize) {
		if (cancelled.load()) {
			return false;
		}
		const auto length = std::min(size - offset, kBlockSize);
		auto block = disk.isOpen()
			? disk.read(length)
			: content.mid(offset, length);
		const auto wipe = gsl::finally([&] { WipeAndClear(block); });
		if (block.size() != length) {
			return false;
		}
		if (hasher) {
			hasher->addData(block);
		}
		const auto encrypted = crypt.finish(bytes::make_span(block));
		if (_encrypted->write(encrypted) != encrypted.size()) {
			return false;
		}
	}
	_size = (size + 15) & ~int64(15);
	const auto ok = (!disk.isOpen()
		|| (disk.error() == QFileDevice::NoError
			&& disk.size() == size
			&& modified == QFileInfo(disk).lastModified()))
		&& _encrypted->flush()
		&& _encrypted->size() == _size;
	if (ok && hasher && sourceSha256) {
		*sourceSha256 = hasher->result();
	}
	return ok;
}

struct SecretFileUpload::ResumeState {
	QString cachePath;
	QByteArray cacheKey;
	SecretChats::UploadResumeCheckpoint checkpoint;

	~ResumeState() {
		if (cacheKey.isDetached()) {
			WipeAndClear(cacheKey);
		}
	}
};

namespace {

struct CheckpointDrainWaiter {
	QString basePath;
	FnMut<void()> done;
};

} // namespace

struct SecretFileUpload::CheckpointControl {
	QString cachePath;
	std::shared_ptr<std::atomic<bool>> blocked
		= std::make_shared<std::atomic<bool>>(false);
	std::shared_ptr<std::atomic<bool>> cancelled;
};

namespace {

struct CheckpointRegistry {
	std::vector<std::weak_ptr<SecretFileUpload::CheckpointControl>> active;
	base::flat_map<QString, int> inFlight;
	std::vector<CheckpointDrainWaiter> waiters;
};

[[nodiscard]] CheckpointRegistry &Checkpoints() {
	static auto registry = CheckpointRegistry();
	return registry;
}

[[nodiscard]] bool HasInFlightCheckpoints(const QString &basePath) {
	for (const auto &[cachePath, count] : Checkpoints().inFlight) {
		if (count > 0 && cachePath.startsWith(basePath)) {
			return true;
		}
	}
	return false;
}

void NotifyCheckpointWaiters() {
	auto &registry = Checkpoints();
	auto ready = std::vector<FnMut<void()>>();
	for (auto i = registry.waiters.begin(); i != registry.waiters.end();) {
		if (!HasInFlightCheckpoints(i->basePath)) {
			ready.push_back(std::move(i->done));
			i = registry.waiters.erase(i);
		} else {
			++i;
		}
	}
	for (auto &done : ready) {
		if (done) {
			done();
		}
	}
}

[[nodiscard]] FnMut<void()> TrackCheckpointOp(const QString &cachePath) {
	if (cachePath.isEmpty()) {
		return nullptr;
	}
	++Checkpoints().inFlight[cachePath];
	return [cachePath] {
		auto &inFlight = Checkpoints().inFlight;
		if (const auto i = inFlight.find(cachePath); i != inFlight.end()) {
			if (--i->second <= 0) {
				inFlight.erase(i);
			}
		}
		NotifyCheckpointWaiters();
	};
}

} // namespace

SecretFileUpload::SecretFileUpload(
	FnMut<void()> released,
	std::shared_ptr<void> resumeSlot)
: _released(std::move(released))
, _resumeSlot(std::move(resumeSlot))
, _cancelled(std::make_shared<std::atomic<bool>>(false))
, _control(std::make_shared<CheckpointControl>()) {
	_control->cancelled = _cancelled;
	if (QThread::isMainThread()) {
		auto &active = Checkpoints().active;
		std::erase_if(active, [](const auto &item) {
			return item.expired();
		});
		active.push_back(_control);
	}
}

QByteArray SecretFileUpload::takePlaybackBytes() {
	return base::take(_playback);
}

int SecretFileUpload::playbackSize() const {
	return _playback.size();
}

SecretFileUpload::~SecretFileUpload() {
	if (_released) {
		crl::on_main(std::move(_released));
	}
	WipeAndClear(_playback);
	auto pendingFlush = (_resumeDirty
		&& _resume
		&& !_resumeCleared
		&& !_control->blocked->load()
		&& !cancelled())
		? std::move(_resume)
		: nullptr;
	_resume.reset();
	_cancelled->store(true);
	if (!QThread::isMainThread()) {
		auto slot = std::move(_resumeSlot);
		_worker.with([slot = std::move(slot)](Worker &worker) mutable {
			worker.close();
			if (slot.use_count() > 0) {
				crl::on_main([slot = std::move(slot)]() mutable {
					slot.reset();
				});
			}
		});
		return;
	}
	auto tracked = pendingFlush
		? TrackCheckpointOp(pendingFlush->cachePath)
		: FnMut<void()>();
	auto blocked = _control->blocked;
	auto slot = std::move(_resumeSlot);
	_worker.with([
		release = SecretChatContext::HoldExit(),
		tracked = std::move(tracked),
		blocked = std::move(blocked),
		slot = std::move(slot),
		flush = std::move(pendingFlush)
	](Worker &worker) mutable {
		if (flush && !blocked->load()) {
			SecretChats::SaveUploadResumeCheckpoint(
				flush->cachePath,
				flush->cacheKey,
				flush->checkpoint);
		}
		worker.close();
		crl::on_main([
			release = std::move(release),
			tracked = std::move(tracked),
			slot = std::move(slot)
		]() mutable {
			slot.reset();
			if (tracked) {
				tracked();
			}
			release();
		});
	});
}

void SecretFileUpload::StopAndDrainCheckpoints(
		const QString &basePath,
		FnMut<void()> done) {
	if (!basePath.isEmpty()) {
		auto &active = Checkpoints().active;
		for (auto i = active.begin(); i != active.end();) {
			if (const auto control = i->lock()) {
				if (control->cachePath.startsWith(basePath)) {
					control->blocked->store(true);
					if (control->cancelled) {
						control->cancelled->store(true);
					}
				}
				++i;
			} else {
				i = active.erase(i);
			}
		}
		if (HasInFlightCheckpoints(basePath)) {
			Checkpoints().waiters.push_back({
				.basePath = basePath,
				.done = std::move(done),
			});
			return;
		}
	}
	if (done) {
		done();
	}
}

Task<std::shared_ptr<const QString>> SecretFileUpload::Reserve(
		SecretChatQueue &queue) {
	auto worker = crl::object_on_queue<Worker>();
	co_return co_await queue.call(worker, &Worker::reserve);
}

std::shared_ptr<const QString> SecretFileUpload::ReservePrepared() {
	const auto path = PreparationDirectory();
	if (QFileInfo(path).isSymLink()
		|| Core::PreparePrivateTempDirectory(path) != path) {
		return nullptr;
	}
	const auto file = ReserveFile(nullptr, QDir(path));
	return file
		? std::shared_ptr<const QString>(file, &file->path)
		: nullptr;
}

namespace {

void CleanStaleFiles(const QDir &temp) {
	for (const auto &info : temp.entryInfoList(
			{ kPrefix + u"*"_q },
			QDir::Files | QDir::Hidden)) {
		if (info.isSymLink()) {
			continue;
		}
		const auto entry = info.filePath();
		const auto marker = entry.endsWith(kLockSuffix);
		const auto path = marker ? entry.chopped(kLockSuffix.size()) : entry;
		if (marker && QFileInfo::exists(path)) {
			continue;
		}
		const auto lockPath = path + kLockSuffix;
		if (auto lock = Lock::AcquirePath(lockPath)) {
			const auto current = QFileInfo(path);
			if (current.isSymLink()
				|| (current.exists()
					&& (marker || !QFile::remove(path)))) {
				continue;
			}
			lock.reset();
			QFile::remove(lockPath);
		}
	}
}

} // namespace

void SecretFileUpload::CleanStale() {
	CleanStaleFiles(QDir::temp());
	const auto path = PreparationDirectory();
	if (!QFileInfo(path).isSymLink() && Core::IsOwnTempDirectory(path)) {
		CleanStaleFiles(QDir(path));
	}
}

Task<FileSecret> SecretFileUpload::prepare(
		SecretChatQueue &queue,
		FilePrepareResult &file,
		SecretChats::UploadResumeContext resume) {
	auto input = std::make_unique<Source>();
	input->path = file.filepath;
	input->content = file.content;
	input->parts = file.fileparts;
	input->photo = file.type == SendMediaType::Photo;
	input->size = file.filesize;
	input->resume = resume;
	if (file.document.type() == mtpc_document) {
		const auto &data = file.document.c_document();
		input->playback = ranges::any_of(
			data.vattributes().v,
			[](const MTPDocumentAttribute &attribute) {
				return attribute.type() == mtpc_documentAttributeAnimated
					|| attribute.type() == mtpc_documentAttributeVideo;
			});
		input->needsThumb = input->playback && file.thumb.isNull();
	}
	_control->cachePath = resume.cachePath;
	if (resume.valid()) {
		input->releaseTracked = TrackCheckpointOp(resume.cachePath);
	}
	input->lifetime = file.temporaryPath;
	auto sealed = co_await queue.call(
		_worker,
		&Worker::prepare,
		std::move(input),
		_cancelled);
	if (!sealed || cancelled()) {
		co_return {};
	}
	if (sealed->resumed) {
		UpdatePreparedFileId(file, sealed->resumedFileId);
		_resumedParts = sealed->resumedParts;
		_resumedPartSize = sealed->resumedPartSize;
		_lastPersistedParts = sealed->resumedParts;
		_partTracker = SecretChats::UploadPartTracker(sealed->resumedParts);
	}
	if (resume.valid()
		&& !_resumeCleared
		&& !_control->blocked->load()
		&& sealed->sourceSha256.size() == 32) {
		auto state = std::make_unique<ResumeState>();
		state->cachePath = std::move(resume.cachePath);
		state->cacheKey = std::move(resume.cacheKey);
		auto &checkpoint = state->checkpoint;
		checkpoint.fileId = file.id;
		checkpoint.plaintextSize = sealed->secret.size;
		checkpoint.encryptedSize = sealed->size;
		checkpoint.partSize = _resumedPartSize;
		checkpoint.sentParts = _resumedParts;
		checkpoint.fingerprint = SecretChats::FileFingerprint(sealed->secret);
		checkpoint.mediaType = resume.mediaType;
		checkpoint.sourceSize = resume.sourceSize;
		checkpoint.sourceMtimeMs = resume.sourceMtimeMs;
		checkpoint.sourcePath = std::move(resume.sourcePath);
		checkpoint.sourceSha256 = std::move(sealed->sourceSha256);
		checkpoint.secret = sealed->secret;
		_resume = std::move(state);
	}
	file.filepath.clear();
	file.temporaryPath.reset();
	_playback = std::move(sealed->playback);
	if (!sealed->thumbnail.isNull()) {
		file.thumb = std::move(sealed->thumbnail);
	}
	if (file.content.isDetached()) {
		WipeAndClear(file.content);
	}
	file.content = std::move(sealed->content);
	file.filesize = sealed->size;
	file.bigFileThresholdOverride = kMaxFileInMemory;
	if (file.type == SendMediaType::Photo) {
		for (auto &part : file.fileparts) {
			if (part.isDetached()) {
				WipeAndClear(part);
			}
		}
		file.fileparts = std::move(sealed->parts);
		file.partssize = sealed->size;
		file.filemd5 = std::move(sealed->md5);
	}
	for (auto &part : file.thumbparts) {
		WipeAndClear(part);
	}
	file.thumbparts.clear();
	file.thumbmd5.clear();
	co_return std::move(sealed->secret);
}

int SecretFileUpload::resumedParts(int partSize, int totalParts) const {
	return (_resumedParts > 0
		&& partSize > 0
		&& _resumedPartSize == partSize
		&& _resumedParts < totalParts)
		? _resumedParts
		: 0;
}

void SecretFileUpload::recordPartAcknowledged(
		int partIndex,
		int partSize,
		int totalParts) {
	if (!_partTracker.markAcknowledged(partIndex)
		|| !_resume
		|| _resumeCleared
		|| partSize <= 0) {
		return;
	}
	const auto acknowledged = _partTracker.acknowledgedParts();
	if (acknowledged <= 0 || acknowledged >= totalParts) {
		return;
	}
	_resume->checkpoint.partSize = partSize;
	_resume->checkpoint.sentParts = acknowledged;
	_resumeDirty = true;
	const auto deltaBytes = int64(acknowledged - _lastPersistedParts)
		* partSize;
	if (acknowledged == 1 || deltaBytes >= kPersistStepBytes) {
		persistResume();
	}
}

void SecretFileUpload::flushResume() {
	if (_resumeDirty && _resume && !_resumeCleared) {
		persistResume();
	}
}

void SecretFileUpload::persistResume() {
	if (!_resume
		|| _resumeCleared
		|| _control->blocked->load()
		|| cancelled()
		|| !_resume->checkpoint.valid()) {
		return;
	}
	_resumeDirty = false;
	_lastPersistedParts = _resume->checkpoint.sentParts;
	auto snapshot = std::make_shared<ResumeState>();
	snapshot->cachePath = _resume->cachePath;
	snapshot->cacheKey = _resume->cacheKey;
	snapshot->checkpoint = _resume->checkpoint;
	auto tracked = TrackCheckpointOp(snapshot->cachePath);
	_worker.with([
		snapshot = std::move(snapshot),
		blocked = _control->blocked,
		tracked = std::move(tracked)
	](Worker &) mutable {
		if (!blocked->load()) {
			SecretChats::SaveUploadResumeCheckpoint(
				snapshot->cachePath,
				snapshot->cacheKey,
				snapshot->checkpoint);
		}
		if (tracked) {
			crl::on_main(std::move(tracked));
		}
	});
}

void SecretFileUpload::clearResume() {
	_resumeCleared = true;
	_resumeDirty = false;
	if (auto state = base::take(_resume)) {
		if (_control->blocked->load()) {
			return;
		}
		auto tracked = TrackCheckpointOp(state->cachePath);
		auto blocked = _control->blocked;
		_worker.with([
			release = SecretChatContext::HoldExit(),
			tracked = std::move(tracked),
			blocked = std::move(blocked),
			state = std::move(state)
		](Worker &) mutable {
			if (!blocked->load()) {
				SecretChats::RemoveUploadResumeCheckpoint(
					state->cachePath,
					state->cacheKey,
					state->checkpoint.sourcePath,
					state->checkpoint.mediaType);
			}
			crl::on_main([
				release = std::move(release),
				tracked = std::move(tracked)
			]() mutable {
				if (tracked) {
					tracked();
				}
				release();
			});
		});
	}
}

void SecretFileUpload::readPart(
		int64 offset,
		int size,
		FnMut<void(QByteArray)> done) {
	_worker.with([offset, size, done = std::move(done)](
			Worker &worker) mutable {
		auto bytes = worker.readPart(offset, size);
		crl::on_main([
			done = std::move(done),
			bytes = std::move(bytes)
		]() mutable {
			done(std::move(bytes));
		});
	});
}

} // namespace Storage
