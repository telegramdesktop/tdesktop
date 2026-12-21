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

	~Source() {
		if (content.isDetached()) {
			WipeAndClear(content);
		}
		for (auto &part : parts) {
			if (part.isDetached()) {
				WipeAndClear(part);
			}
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
	int64 size = 0;

	~Encrypted() {
		WipeAndClear(playback);
		WipeAndClear(secret.key);
		WipeAndClear(secret.iv);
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
		const std::atomic<bool> &cancelled);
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
	result->secret = SecretChats::GenerateFileSecret(size);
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
		if (!spool(disk, content, result->secret, *cancelled)) {
			return nullptr;
		}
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
		const std::atomic<bool> &cancelled) {
	_temporary = ReserveFile(&_encrypted);
	if (!_temporary) {
		return false;
	}
	_lockPath = _temporary->path + kLockSuffix;
	auto crypt = SecretChats::FileEncryptor(secret);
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
		const auto encrypted = crypt.finish(bytes::make_span(block));
		if (_encrypted->write(encrypted) != encrypted.size()) {
			return false;
		}
	}
	_size = (size + 15) & ~int64(15);
	return (!disk.isOpen()
		|| (disk.error() == QFileDevice::NoError
			&& disk.size() == size
			&& modified == QFileInfo(disk).lastModified()))
		&& _encrypted->flush()
		&& _encrypted->size() == _size;
}

SecretFileUpload::SecretFileUpload(FnMut<void()> released)
: _released(std::move(released))
, _cancelled(std::make_shared<std::atomic<bool>>(false)) {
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
	_cancelled->store(true);
	if (!QThread::isMainThread()) {
		return;
	}
	_worker.with([release = SecretChatContext::HoldExit()](
			Worker &worker) mutable {
		worker.close();
		crl::on_main(std::move(release));
	});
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
		FilePrepareResult &file) {
	auto input = std::make_unique<Source>();
	input->path = file.filepath;
	input->content = file.content;
	input->parts = file.fileparts;
	input->photo = file.type == SendMediaType::Photo;
	input->size = file.filesize;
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
	input->lifetime = file.temporaryPath;
	auto sealed = co_await queue.call(
		_worker,
		&Worker::prepare,
		std::move(input),
		_cancelled);
	if (!sealed) {
		co_return {};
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
