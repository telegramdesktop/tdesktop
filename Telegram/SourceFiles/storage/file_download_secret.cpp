#include "storage/file_download_secret.h"

#include "base/algorithm.h"
#include "base/unixtime.h"
#include "core/application.h"
#include "core/file_location.h"
#include "data/data_document.h"
#include "data/data_photo.h"
#include "data/data_session.h"
#include "main/main_account.h"
#include "main/main_session.h"
#include "platform/platform_file_utilities.h"
#include "secret_chats/secret_chats_encryption.h"
#include "secret_chats/secret_chats_file_access.h"
#include "secret_chats/secret_chats_instance.h"
#include "secret_chats/secret_chats_lifetime.h"
#include "storage/file_download_mtproto.h"
#include "storage/storage_media_cache.h"
#include "storage/storage_secret_chat_context.h"
#include "ui/image/image_prepare.h"

#include <QtCore/QBuffer>
#include <QtCore/QDir>
#include <QtCore/QFileInfo>
#include <QtGui/QImageReader>
#include <cstring>
#include <limits>
#include <mutex>
#include <set>

namespace Storage {
namespace {

constexpr auto kWriteWindow = size_t(8);
constexpr auto kMaxExpiryDelay = crl::time(24) * 60 * 60 * 1000;
constexpr auto kPreciseExpiryThreshold = crl::time(5000);

struct ExpirationUpdate {
	const Main::Session *session = nullptr;
	uint64 fileId = 0;
	TimeId destroyAt = 0;
};

[[nodiscard]] rpl::event_stream<> &Shutdowns() {
	static auto result = rpl::event_stream<>();
	return result;
}

[[nodiscard]] rpl::event_stream<ExpirationUpdate> &Expirations() {
	static auto result = rpl::event_stream<ExpirationUpdate>();
	return result;
}

[[nodiscard]] bool ReservePath(const QString &path, bool reserve) {
	static auto paths = std::set<QString>();
	static auto mutex = std::mutex();
	const auto lock = std::lock_guard(mutex);
	return reserve ? paths.emplace(path).second : paths.erase(path) != 0;
}

[[nodiscard]] QByteArray Owned(QByteArray data) {
	return (data.capacity() < data.size())
		? QByteArray(data.constData(), data.size())
		: std::move(data);
}

[[nodiscard]] Images::ReadResult ReadSecretImage(
		QByteArray bytes,
		QSize limit,
		const std::atomic<bool> &cancelled,
		const std::atomic<TimeId> &destroyAt) {
	auto buffer = QBuffer(&bytes);
	const auto format = Images::DetectFormat(&buffer);
	if (format.isEmpty()) {
		return {};
	}
	auto reader = QImageReader(&buffer, format);
	reader.setAutoDetectImageFormat(false);
	reader.setAutoTransform(true);
	const auto size = reader.size();
	if (size.isEmpty()
		|| qint64(size.width()) * size.height() > Images::kReadMaxArea) {
		return {};
	}
	const auto reduce = (size.width() > limit.width())
		|| (size.height() > limit.height());
	static auto mutex = std::mutex();
	auto lock = std::unique_lock(mutex, std::defer_lock);
	if (reduce) {
		lock.lock();
		if (format == "jpeg") {
			const auto scaled = size.scaled(limit, Qt::KeepAspectRatio);
			reader.setScaledSize(scaled.expandedTo(QSize(1, 1)));
		}
	}
	if (cancelled.load()
		|| SecretChats::ExpiredAt(destroyAt.load(), base::unixtime::now())) {
		return {};
	}
	auto result = Images::ReadResult();
	if (!reader.read(&result.image)) {
		return {};
	}
	if (cancelled.load()
		|| SecretChats::ExpiredAt(destroyAt.load(), base::unixtime::now())) {
		return {};
	}
	result.format = format;
	if (result.image.width() > limit.width()
		|| result.image.height() > limit.height()) {
		result.image = result.image.scaled(
			limit,
			Qt::KeepAspectRatio,
			Qt::SmoothTransformation);
	}
	return result;
}

} // namespace

void CancelSecretDownloads() {
	Shutdowns().fire({});
}

void UpdateSecretDownloadExpiration(
		not_null<const Main::Session*> session,
		uint64 fileId,
		TimeId destroyAt) {
	if (destroyAt > 0) {
		Expirations().fire({ session.get(), fileId, destroyAt });
	}
}

struct SecretFileDownload::Content {
	std::unique_ptr<Core::FileLocation> source;
	std::unique_ptr<Core::FileLocation> destination;
	QByteArray bytes;
	QImage image;
	QByteArray format;
	int64 size = 0;
	Failure error = Failure::NoFailure;

	~Content() {
		if (bytes.isDetached()) {
			SecretChats::WipeAndClear(bytes);
		}
		if (!image.isNull() && image.isDetached()) {
			image.fill(0);
		}
	}
};

struct SecretFileDownload::Options {
	SecretChats::FileSecret secret;
	std::unique_ptr<Content> cached;
	QString path;
	QSize imageLimit;

	~Options() {
		SecretChats::WipeAndClear(secret.key);
		SecretChats::WipeAndClear(secret.iv);
	}
};

class SecretFileDownload::Writer final {
public:
	Writer(
		std::shared_ptr<std::atomic<bool>> cancelled,
		std::shared_ptr<std::atomic<TimeId>> destroyAt,
		QString path,
		int64 size);
	~Writer();
	[[nodiscard]] Failure write(int64 offset, const QByteArray &bytes);
	[[nodiscard]] auto prepare(std::unique_ptr<Options> input)
	-> std::unique_ptr<Content>;
	void close(bool keep);

private:
	[[nodiscard]] bool stopped() const;
	[[nodiscard]] bool open(const QString &name);
	[[nodiscard]] bool copyFile(
		const Core::FileLocation &source,
		const QString &destination,
		int64 size);
	[[nodiscard]] Failure decryptFile(SecretChats::FileSecret &secret);
	const std::shared_ptr<std::atomic<bool>> _cancelled;
	const std::shared_ptr<std::atomic<TimeId>> _destroyAt;
	const QString _path;
	const int64 _size;
	QString _reservation;
	std::unique_ptr<QFile> _file;
	std::unique_ptr<Options> _options;
	int64 _decrypted = 0;
	QByteArray _data;
	bool _failed = false;
	bool _plain = false;

};

SecretFileDownload::Writer::Writer(
	std::shared_ptr<std::atomic<bool>> cancelled,
	std::shared_ptr<std::atomic<TimeId>> destroyAt,
	QString path,
	int64 size)
: _cancelled(std::move(cancelled))
, _destroyAt(std::move(destroyAt))
, _path(std::move(path))
, _size(size) {
}

SecretFileDownload::Writer::~Writer() {
	close(false);
}

bool SecretFileDownload::Writer::stopped() const {
	return _cancelled->load()
		|| SecretChats::ExpiredAt(_destroyAt->load(), base::unixtime::now());
}

auto SecretFileDownload::Writer::write(int64 offset, const QByteArray &bytes)
-> Failure {
	if (stopped() || _failed) {
		return Failure::OtherFailure;
	}
	if (_path.isEmpty()) {
		if (_size > kMaxFileInMemory) {
			return Failure::OtherFailure;
		}
		if (_data.isEmpty()) {
			_data.resize(_size);
		}
		memcpy(_data.data() + offset, bytes.constData(), bytes.size());
	} else if ((!_file && !open(_path))
		|| !Platform::File::IsUnmoved(*_file)
		|| !_file->seek(offset)
		|| _file->write(bytes) != bytes.size()
		|| !_file->flush()) {
		_failed = true;
		return Failure::FileWriteFailure;
	}
	return Failure::NoFailure;
}

auto SecretFileDownload::Writer::prepare(std::unique_ptr<Options> input)
-> std::unique_ptr<Content> {
	if (input) {
		_options = std::move(input);
	}
	auto &options = *_options;
	const auto cached = bool(options.cached);
	auto result = cached
		? std::move(options.cached)
		: std::make_unique<Content>();
	auto &secret = options.secret;
	result->size = secret.size;
	if (stopped() || _failed) {
		result->error = Failure::OtherFailure;
		return result;
	}
	if (result->source) {
		if (!copyFile(*result->source, options.path, secret.size)) {
			result->error = Failure::FileWriteFailure;
			return result;
		}
		result->source.reset();
	} else if (!cached) {
		if (_file) {
			result->error = decryptFile(secret);
			if (result->error != Failure::NoFailure) {
				return result;
			} else if (_decrypted < _size) {
				return nullptr;
			}
		} else if (!SecretChats::DecryptFileContentsInPlace(secret, _data)) {
			result->error = Failure::OtherFailure;
			return result;
		} else {
			result->bytes = std::move(_data);
		}
	}
	if (stopped()) {
		result->error = Failure::OtherFailure;
		return result;
	}
	if (!options.imageLimit.isEmpty() && !result->bytes.isEmpty()) {
		auto read = ReadSecretImage(
			result->bytes,
			options.imageLimit,
			*_cancelled,
			*_destroyAt);
		result->image = std::move(read.image);
		result->format = std::move(read.format);
	}
	if (!options.path.isEmpty() && !_file) {
		if (stopped() || !open(options.path)) {
			result->error = Failure::FileWriteFailure;
			return result;
		}
		_plain = true;
		if (stopped()
			|| _file->write(result->bytes) != result->bytes.size()) {
			result->error = Failure::FileWriteFailure;
			return result;
		}
	}
	if (_file) {
		if (stopped()
			|| !_file->flush()
			|| !Platform::File::IsUnmoved(*_file)) {
			result->error = Failure::FileWriteFailure;
			return result;
		}
		Platform::File::PostprocessDownloaded(_file->fileName());
		auto location = std::make_unique<Core::FileLocation>(
			_file->fileName());
		if (location->size != result->size
			|| !location->check()
			|| !Platform::File::IsUnmoved(*_file)) {
			result->error = Failure::FileWriteFailure;
		} else {
			result->destination = std::move(location);
		}
	}
	return result;
}

void SecretFileDownload::Writer::close(bool keep) {
	if (_file) {
		if (keep) {
			_file->close();
		} else {
			if (_plain && !_file->resize(0)) {
				LOG(("SecretChats Error: could not truncate export."));
			}
			Platform::File::CloseAndRemoveIfUnmoved(*_file);
		}
		_file.reset();
	}
	if (!_reservation.isEmpty()) {
		const auto released = ReservePath(_reservation, false);
		Assert(released);
		_reservation.clear();
	}
	_options.reset();
	SecretChats::WipeAndClear(_data);
}

bool SecretFileDownload::Writer::open(const QString &name) {
	const auto info = QFileInfo(name);
	if (info.isSymLink() || (info.exists() && !info.isFile())) {
		return false;
	}
	const auto parent = info.absoluteDir().canonicalPath();
	if (parent.isEmpty()) {
		return false;
	}
	const auto path = QDir(parent).filePath(
		info.fileName()).toCaseFolded();
	if (!ReservePath(path, true)) {
		return false;
	}
	_reservation = path;
	auto file = std::make_unique<QFile>(info.absoluteFilePath());
	file->moveToThread(nullptr);
	const auto mode = info.exists()
		? QIODevice::ExistingOnly
		: QIODevice::NewOnly;
	if (stopped() || !file->open(QIODevice::ReadWrite | mode)) {
		return false;
	}
	if (!Platform::File::IsUnmoved(*file)
		|| stopped()
		|| !file->resize(0)) {
		if (mode == QIODevice::NewOnly) {
			Platform::File::CloseAndRemoveIfUnmoved(*file);
		}
		return false;
	}
	_file = std::move(file);
	return true;
}

bool SecretFileDownload::Writer::copyFile(
		const Core::FileLocation &source,
		const QString &destination,
		int64 size) {
	if (source.size != size || !source.accessEnable()) {
		return false;
	}
	const auto access = gsl::finally([&] { source.accessDisable(); });
	auto input = QFile(source.name());
	if (!source.check()
		|| !input.open(QIODevice::ReadOnly)
		|| QFileInfo(input) == QFileInfo(destination)
		|| !open(destination)) {
		return false;
	}
	_plain = true;
	for (auto left = size; left > 0;) {
		const auto length = std::min<int64>(left, kDownloadPartSize);
		if (stopped()) {
			return false;
		}
		auto block = input.read(length);
		const auto wipe = gsl::finally([&] {
			SecretChats::WipeAndClear(block);
		});
		if (block.size() != length
			|| stopped()
			|| !Platform::File::IsUnmoved(*_file)
			|| _file->write(block) != length) {
			return false;
		}
		left -= length;
	}
	return input.atEnd();
}

auto SecretFileDownload::Writer::decryptFile(SecretChats::FileSecret &secret)
-> Failure {
	const auto size = _file->size();
	const auto plain = secret.size;
	if (size != _size
		|| size < plain
		|| size % 16
		|| size - plain >= 16) {
		return Failure::OtherFailure;
	}
	if (_decrypted < size) {
		const auto length = std::min<int64>(
			int64(kWriteWindow) * kDownloadPartSize,
			size - _decrypted);
		if (stopped() || !_file->seek(_decrypted)) {
			return Failure::FileWriteFailure;
		}
		auto block = _file->read(length);
		const auto wipe = gsl::finally([&] {
			SecretChats::WipeAndClear(block);
		});
		const auto cipherTail = block.right(16);
		secret.size = std::min(length, plain - _decrypted);
		const auto valid = (block.size() == length)
			&& SecretChats::DecryptFileContentsInPlace(secret, block);
		secret.size = plain;
		if (!valid) {
			return Failure::OtherFailure;
		}
		if (_decrypted + length < size) {
			memcpy(secret.iv.data(), cipherTail.constData(), 16);
			memcpy(
				secret.iv.data() + 16,
				block.constData() + length - 16,
				16);
		}
		if (stopped()
			|| !Platform::File::IsUnmoved(*_file)
			|| !_file->seek(_decrypted)) {
			return Failure::FileWriteFailure;
		}
		_plain = true;
		if (_file->write(block) != block.size()) {
			return Failure::FileWriteFailure;
		}
		_decrypted += length;
	}
	if (_decrypted < size) {
		return Failure::NoFailure;
	}
	return _file->resize(plain)
		? Failure::NoFailure
		: Failure::FileWriteFailure;
}

SecretFileDownload::SecretFileDownload(
	not_null<mtpFileLoader*> loader,
	uint64 fileId,
	uint64 remoteId)
: _loader(loader)
, _fileId(fileId)
, _remoteId(remoteId)
, _cancelled(std::make_shared<std::atomic<bool>>(false))
, _destroyAt(std::make_shared<std::atomic<TimeId>>(0))
, _expiryTimer([this] { checkExpiration(); }) {
}

SecretFileDownload::~SecretFileDownload() {
	cancel();
}

bool SecretFileDownload::accessible() const {
	if (_closed
		|| _cancelled->load()
		|| SecretChats::ExpiredAt(_destroyAt->load(), base::unixtime::now())
		|| Core::Quitting()
		|| Core::App().passcodeLocked()
		|| _loader->session().account().destroyingSession()) {
		return false;
	}
	const auto &owner = _loader->session().secretChats();
	return _fileId
		&& _remoteId
		&& _chat
		&& _loader->objId() == _fileId
		&& owner.remoteFileId(_fileId) == _remoteId
		&& owner.fileSecretChat(_fileId) == _chat;
}

void SecretFileDownload::applyExpiration(TimeId destroyAt) {
	if (destroyAt <= 0 || _closed) {
		return;
	}
	const auto current = _destroyAt->load();
	if (current > 0 && current <= destroyAt) {
		return;
	}
	_destroyAt->store(destroyAt);
	checkExpiration();
}

void SecretFileDownload::checkExpiration() {
	if (_closed) {
		return;
	}
	const auto destroyAt = _destroyAt->load();
	const auto now = base::unixtime::now();
	if (!accessible() || SecretChats::ExpiredAt(destroyAt, now)) {
		fail(Failure::NoFailure);
		return;
	}
	if (destroyAt > now) {
		const auto delay = std::min(
			crl::time(destroyAt - now) * crl::time(1000),
			kMaxExpiryDelay);
		_expiryTimer.callOnce(
			delay,
			(delay <= kPreciseExpiryThreshold)
				? Qt::PreciseTimer
				: Qt::CoarseTimer);
	}
}

bool SecretFileDownload::start() {
	const auto guard = shared_from_this();
	if (_closed || _finishing) {
		return false;
	}
	if (!_bound) {
		auto &session = _loader->session();
		_chat = session.secretChats().fileSecretChat(_fileId).value_or(
			SecretChatId());
		_bound = true;
		const auto revoke = [weak = weak_from_this()] {
			if (const auto strong = weak.lock(); strong && !strong->_closed) {
				strong->fail(Failure::NoFailure);
			}
		};
		Shutdowns().events() | rpl::on_next(revoke, _lifetime);
		Expirations().events(
		) | rpl::on_next([weak = weak_from_this()](
				const ExpirationUpdate &update) {
			if (const auto strong = weak.lock()
				; strong
				&& !strong->_closed
				&& update.session == &strong->_loader->session()
				&& update.fileId == strong->_fileId) {
				strong->applyExpiration(update.destroyAt);
			}
		}, _lifetime);
		session.account().sessionChanges(
		) | rpl::on_next([revoke](Main::Session *current) {
			if (!current) {
				revoke();
			}
		}, _lifetime);
		Core::App().passcodeLockChanges(
		) | rpl::on_next([revoke](bool locked) {
			if (locked) {
				revoke();
			}
		}, _lifetime);
		applyExpiration(SecretChats::FileExpiration(&session, _fileId));
		if (_closed) {
			return false;
		}
	}
	if (!accessible()) {
		fail(Failure::NoFailure);
		return false;
	}
	const auto size = _loader->_fullSize;
	if (size <= 0
		|| size > std::numeric_limits<int64>::max() - kDownloadPartSize
		|| (size > kMaxFileInMemory
			&& (_loader->_filename.isEmpty()
				|| _loader->_toCache == LoadToCacheAsWell))) {
		fail(Failure::OtherFailure);
		return false;
	}
	_loader->_loadSize = size;
	return true;
}

bool SecretFileDownload::hasCapacity() const {
	return !_closed
		&& !_finishing
		&& !_cancelled->load()
		&& _pendingWrites + _requested.size() < kWriteWindow;
}

bool SecretFileDownload::ready() {
	if (!accessible()) {
		_cancelled->store(true);
		crl::on_main([weak = weak_from_this()] {
			if (const auto strong = weak.lock(); strong && !strong->_closed) {
				strong->fail(Failure::NoFailure);
			}
		});
		return false;
	}
	return true;
}

void SecretFileDownload::requested(int64 offset) {
	const auto inserted = _requested.emplace(offset).second;
	Assert(inserted);
}

bool SecretFileDownload::receive(int64 offset, const QByteArray &data) {
	if (!accessible()) {
		fail(Failure::NoFailure);
		return false;
	}
	const auto size = _loader->_fullSize;
	if (!_requested.remove(offset)
		|| offset < 0
		|| offset >= size
		|| data.size() != std::min<int64>(kDownloadPartSize, size - offset)) {
		fail(Failure::OtherFailure);
		return false;
	}
	if (!_writer) {
		_writer = std::make_unique<crl::object_on_queue<Writer>>(
			base::duplicate(_cancelled),
			base::duplicate(_destroyAt),
			(_loader->_toCache == LoadToFileOnly)
				? _loader->_filename
				: QString(),
			int64(size));
	}
	++_pendingWrites;
	_writer->with([
		weak = weak_from_this(),
		offset,
		bytes = Owned(data)
	](Writer &writer) {
		const auto error = writer.write(offset, bytes);
		crl::on_main([weak, error, length = bytes.size()] {
			if (const auto strong = weak.lock(); strong && !strong->_closed) {
				strong->stored(error, length);
			}
		});
	});
	if (!_loader->haveSentRequests() && _loader->_nextRequestOffset >= size) {
		_loader->_lastComplete = true;
		_loader->removeFromQueue();
	}
	return true;
}

void SecretFileDownload::stored(Failure error, int64 length) {
	--_pendingWrites;
	if (!accessible()) {
		fail(Failure::NoFailure);
		return;
	} else if (error != Failure::NoFailure) {
		fail(error);
		return;
	}
	_written += length;
	if (_loader->_lastComplete && !_pendingWrites) {
		if (_written != _loader->_fullSize || !_requested.empty()) {
			fail(Failure::OtherFailure);
			return;
		}
		prepare();
	} else {
		_loader->session().downloader().checkSendNextAfterSuccess(
			_loader->dcId());
		if (!_closed) {
			_loader->notifyAboutProgress();
		}
	}
}

bool SecretFileDownload::read(
		not_null<MediaCache*> cache,
		const Cache::Key &key) {
	const auto guard = shared_from_this();
	if (!accessible()) {
		fail(Failure::NoFailure);
		return false;
	}
	cache->get(key, [weak = weak_from_this()](QByteArray &&bytes) {
		auto content = std::make_unique<Content>();
		content->bytes = Owned(std::move(bytes));
		crl::on_main([weak, content = std::move(content)]() mutable {
			if (const auto strong = weak.lock(); strong && !strong->_closed) {
				strong->cached(std::move(content->bytes));
			} else {
				discard(std::move(content));
			}
		});
	});
	return true;
}

void SecretFileDownload::cached(QByteArray data) {
	auto content = std::make_unique<Content>();
	content->bytes = std::move(data);
	if (!start()) {
		discard(std::move(content));
		return;
	}
	_cached = std::move(content);
	if (_cached->bytes.isEmpty()
		|| _cached->bytes.size() > kMaxFileInMemory) {
		miss();
		return;
	}
	_loader->_localStatus = mtpFileLoader::LocalStatus::Loading;
	prepare();
}

void SecretFileDownload::copy(const Core::FileLocation &source) {
	if (start()) {
		_cached = std::make_unique<Content>();
		_cached->source = std::make_unique<Core::FileLocation>(source);
		_loader->_localStatus = mtpFileLoader::LocalStatus::Loading;
		prepare();
	}
}

void SecretFileDownload::miss() {
	discard(std::move(_cached));
	_finishing = false;
	_loader->_localStatus = mtpFileLoader::LocalStatus::NotFound;
	_loader->start();
}

void SecretFileDownload::prepare() {
	if (!accessible()) {
		fail(Failure::NoFailure);
		return;
	}
	_finishing = true;
	auto &owner = _loader->session().secretChats();
	if (auto key = owner.fileSecret(_fileId)) {
		prepareWithKey(std::move(*key));
		return;
	} else if (!accessible()) {
		fail(Failure::NoFailure);
		return;
	}
	const auto restore = [weak = weak_from_this()]() -> SecretChats::Task<> {
		const auto strong = weak.lock();
		if (!strong || strong->_closed) {
			co_return;
		}
		auto &owner = strong->_loader->session().secretChats();
		const auto ok = co_await owner.restoreFileSecret(strong->_fileId);
		if (strong->_closed) {
			co_return;
		} else if (!strong->accessible()) {
			strong->fail(Failure::NoFailure);
			co_return;
		}
		if (auto key = ok
				? owner.fileSecret(strong->_fileId)
				: std::nullopt) {
			strong->prepareWithKey(std::move(*key));
		} else {
			strong->fail(Failure::OtherFailure);
		}
	};
	if (!owner.enqueue(restore, _cached ? _cached->bytes.size() : 0)) {
		fail(Failure::OtherFailure);
	}
}

void SecretFileDownload::prepareWithKey(SecretChats::FileSecret key) {
	if (!accessible()) {
		SecretChats::WipeAndClear(key.key);
		SecretChats::WipeAndClear(key.iv);
		fail(Failure::NoFailure);
		return;
	}
	auto options = std::make_unique<Options>();
	key.key.detach();
	key.iv.detach();
	options->secret = std::move(key);
	if (_cached
		&& !_cached->source
		&& _cached->bytes.size() != options->secret.size) {
		miss();
		return;
	}
	options->cached = std::move(_cached);
	options->path = _loader->_filename;
	if (_loader->_decodeImageInBackground
		|| _loader->_locationType == UnknownFileLocation) {
		const auto side = PhotoData::SideLimit();
		options->imageLimit = QSize(side, side);
	} else if (const auto document = _loader->session().data()
			.secretDocumentIfExists(_fileId)
		; document
		&& document->sticker()
		&& !document->sticker()->isAnimated()) {
		options->imageLimit = QSize(kStickerSideSize, kStickerSideSize);
	}
	if (!_writer) {
		_writer = std::make_unique<crl::object_on_queue<Writer>>(
			base::duplicate(_cancelled),
			base::duplicate(_destroyAt),
			QString(),
			int64(_loader->_fullSize));
	}
	process(std::move(options));
}

void SecretFileDownload::process(std::unique_ptr<Options> options) {
	if (!accessible()) {
		fail(Failure::NoFailure);
		return;
	}
	_writer->with([
		weak = weak_from_this(),
		options = std::move(options),
		release = SecretChatContext::HoldExit()
	](Writer &writer) mutable {
		auto result = writer.prepare(std::move(options));
		crl::on_main([
			weak,
			result = std::move(result),
			release = std::move(release)
		]() mutable {
			if (const auto strong = weak.lock(); strong && !strong->_closed) {
				strong->publish(std::move(result));
			} else {
				discard(std::move(result));
			}
			release();
		});
	});
}

void SecretFileDownload::discard(std::unique_ptr<Content> content) {
	if (!content) {
		return;
	}
	crl::async([
		content = std::move(content),
		release = SecretChatContext::HoldExit()
	]() mutable {
		content.reset();
		crl::on_main(std::move(release));
	});
}

void SecretFileDownload::publish(std::unique_ptr<Content> result) {
	if (!accessible()) {
		discard(std::move(result));
		fail(Failure::NoFailure);
		return;
	} else if (!result) {
		process(nullptr);
		return;
	} else if (result->error != Failure::NoFailure) {
		const auto error = result->error;
		discard(std::move(result));
		fail(error);
		return;
	}
	const auto local = (_loader->_localStatus
		== mtpFileLoader::LocalStatus::Loading);
	if (!local
		&& _loader->_toCache == LoadToCacheAsWell
		&& !result->bytes.isEmpty()
		&& result->bytes.size() <= kMaxFileInMemory) {
		const auto key = _loader->cacheKey();
		const auto tag = _loader->_cacheTag;
		if (const auto cache = _loader->cacheDatabase()
			; cache && accessible() && (key.low || key.high)) {
			cache->put(
				key,
				Cache::details::TaggedValue(
					base::duplicate(result->bytes),
					tag));
		}
	}
	if (!accessible()) {
		discard(std::move(result));
		fail(Failure::NoFailure);
		return;
	}
	_loader->_loadSize = _loader->_fullSize = _written = result->size;
	_loader->_secretExport = std::move(result->destination);
	_loader->_data = std::move(result->bytes);
	_loader->_imageData = std::move(result->image);
	_loader->_imageFormat = std::move(result->format);
	_loader->_imageRead = true;
	if (local) {
		_loader->_localStatus = mtpFileLoader::LocalStatus::Loaded;
	}
	close(true);
	_loader->notifyFinished();
}

void SecretFileDownload::fail(Failure reason) {
	if (!_closed) {
		_loader->cancel(reason);
	}
}

void SecretFileDownload::cancel() {
	close(false);
}

void SecretFileDownload::close(bool keep) {
	if (std::exchange(_closed, true)) {
		return;
	}
	_expiryTimer.cancel();
	_lifetime.destroy();
	discard(std::move(_cached));
	if (!keep) {
		_cancelled->store(true);
		_written = 0;
	}
	if (_writer) {
		_writer->with([
			keep,
			release = SecretChatContext::HoldExit()
		](Writer &writer) mutable {
			writer.close(keep);
			crl::on_main(std::move(release));
		});
		_writer.reset();
	}
}

} // namespace Storage
