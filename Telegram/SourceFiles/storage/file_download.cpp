/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "storage/file_download.h"

#include "apiwrap.h"
#include "base/bytes.h"
#include "core/application.h"
#include "core/file_location.h"
#include "data/data_document.h"
#include "data/data_file_origin.h"
#include "data/data_session.h"
#include "main/main_session.h"
#include "mainwidget.h"
#include "platform/platform_file_utilities.h"
#include "storage/file_download_mtproto.h"
#include "storage/file_download_secret.h"
#include "storage/file_download_web.h"
#include "storage/storage_account.h"
#include "storage/storage_media_cache.h"

namespace {

constexpr char kPartialPrefix[] = "partial:";
constexpr auto kPartialPrefixSize = int(sizeof(kPartialPrefix) - 1);

[[nodiscard]] QByteArray OwningBytes(const QByteArray &data) {
	// QByteArray::fromRawData() makes an array whose bytes live outside its
	// own refcounted block, and every copy of it keeps pointing there, so it
	// dangles once those bytes are freed. Qt marks such an array by leaving
	// its allocated capacity at zero, while an array that owns its block
	// always reports a capacity of at least size(), so only a borrowing one
	// can report capacity() < size(). Measured on Qt 5.15.19 and 6.11.1.
	return (data.capacity() < data.size())
		? QByteArray(data.constData(), data.size())
		: data;
}

[[nodiscard]] QByteArray LoadedImageContent(
		const QByteArray &data,
		int64 loadSize) {
	return (loadSize > 0 && loadSize < data.size())
		? QByteArray::fromRawData(data.constData(), loadSize)
		: data;
}

class FromMemoryLoader final : public FileLoader {
public:
	FromMemoryLoader(
		not_null<Main::Session*> session,
		const QByteArray &data,
		const QString &toFile,
		int64 loadSize,
		int64 fullSize,
		LocationType locationType,
		LoadToCacheSetting toCache,
		LoadFromCloudSetting fromCloud,
		bool autoLoading,
		uint8 cacheTag);

private:
	Storage::Cache::Key cacheKey() const override;
	std::optional<MediaKey> fileLocationKey() const override;
	void cancelHook() override;
	void startLoading() override;

	QByteArray _data;

};

FromMemoryLoader::FromMemoryLoader(
	not_null<Main::Session*> session,
	const QByteArray &data,
	const QString &toFile,
	int64 loadSize,
	int64 fullSize,
	LocationType locationType,
	LoadToCacheSetting toCache,
	LoadFromCloudSetting fromCloud,
	bool autoLoading,
	uint8 cacheTag
) : FileLoader(
	session,
	toFile,
	loadSize,
	fullSize,
	locationType,
	toCache,
	fromCloud,
	autoLoading,
	cacheTag)
, _data(data) {
}

Storage::Cache::Key FromMemoryLoader::cacheKey() const {
	return {};
}

std::optional<MediaKey> FromMemoryLoader::fileLocationKey() const {
	return std::nullopt;
}

void FromMemoryLoader::cancelHook() {
}

void FromMemoryLoader::startLoading() {
	finishWithBytes(_data);
}

} // namespace

FileLoader::FileLoader(
	not_null<Main::Session*> session,
	const QString &toFile,
	int64 loadSize,
	int64 fullSize,
	LocationType locationType,
	LoadToCacheSetting toCache,
	LoadFromCloudSetting fromCloud,
	bool autoLoading,
	uint8 cacheTag)
: _session(session)
, _autoLoading(autoLoading)
, _cacheTag(cacheTag)
, _filename(toFile)
, _file(_filename)
, _toCache(toCache)
, _fromCloud(fromCloud)
, _loadSize(loadSize)
, _fullSize(fullSize)
, _locationType(locationType) {
	Expects(_loadSize <= _fullSize);
	Expects(!_filename.isEmpty() || (_fullSize <= Storage::kMaxFileInMemory));
}

FileLoader::~FileLoader() {
	Expects(_finished);
}

Main::Session &FileLoader::session() const {
	return *_session;
}

Storage::MediaCache *FileLoader::cacheDatabase(bool create) const {
	return &_session->data().mediaCache();
}

void FileLoader::finishSecretCopy(const Core::FileLocation &source) {
	Expects(_secretFile != nullptr);

	_secretFile->copy(source);
}

void FileLoader::finishWithBytes(const QByteArray &data) {
	if (_secretFile) {
		_secretFile->cached(OwningBytes(data));
		return;
	}
	_data = OwningBytes(data);
	_localStatus = LocalStatus::Loaded;
	if (!_filename.isEmpty() && _toCache == LoadToCacheAsWell) {
		if (!_fileIsOpen) _fileIsOpen = _file.open(QIODevice::WriteOnly);
		if (!_fileIsOpen) {
			cancel(FailureReason::FileWriteFailure);
			return;
		}
		_file.seek(0);
		if (_file.write(_data) != qint64(_data.size()) || !_file.flush()) {
			cancel(FailureReason::FileWriteFailure);
			return;
		}
	}

	_finished = true;
	if (_fileIsOpen) {
		_file.close();
		_fileIsOpen = false;
		Platform::File::PostprocessDownloaded(
			QFileInfo(_file).absoluteFilePath());
	}
	const auto session = _session;
	_updates.fire_done();
	session->notifyDownloaderTaskFinished();
}

QImage FileLoader::imageData() const {
	if (!_secretFile
		&& _imageData.isNull()
		&& !_imageRead
		&& _locationType == UnknownFileLocation) {
		readImage();
	}
	return _imageData;
}

void FileLoader::readImage() const {
	auto read = Images::Read({
		.content = LoadedImageContent(_data, _loadSize),
	});
	_imageRead = true;
	if (!read.image.isNull()) {
		_imageData = std::move(read.image);
		_imageFormat = read.format;
	}
}

Data::FileOrigin FileLoader::fileOrigin() const {
	return Data::FileOrigin();
}

float64 FileLoader::currentProgress() const {
	return _finished
		? 1.
		: !_loadSize
		? 0.
		: std::clamp(float64(currentOffset()) / _loadSize, 0., 1.);
}

bool FileLoader::setFileName(const QString &fileName) {
	if (_toCache != LoadToCacheAsWell
		|| !_filename.isEmpty()
		|| (_secretFile && _secretFile->finishing())) {
		return fileName.isEmpty() || (fileName == _filename);
	}
	_filename = fileName;
	if (!_secretFile) {
		_file.setFileName(_filename);
	}
	return true;
}

void FileLoader::permitLoadFromCloud() {
	_fromCloud = LoadFromCloudOrLocal;
}

void FileLoader::increaseLoadSize(int64 size, bool autoLoading) {
	Expects(size > _loadSize);
	Expects(size <= _fullSize);

	_loadSize = size;
	_autoLoading = autoLoading;
}

void FileLoader::decodeImageInBackground() {
	_decodeImageInBackground = true;
}

void FileLoader::decodeImageAndFinish() {
	const auto weak = base::make_weak(this);
	crl::async([weak, data = _data, loadSize = _loadSize] {
		if (!weak) {
			return;
		}
		auto read = Images::Read({
			.content = LoadedImageContent(data, loadSize),
		});
		crl::on_main(weak, [weak, read = std::move(read)]() mutable {
			if (weak->_cancelled) {
				return;
			}
			weak->_imageRead = true;
			if (!read.image.isNull()) {
				weak->_imageData = std::move(read.image);
				weak->_imageFormat = std::move(read.format);
			}
			weak->notifyFinished();
		});
	});
}

void FileLoader::notifyFinished() {
	_finished = true;
	const auto session = _session;
	_updates.fire_done();
	session->notifyDownloaderTaskFinished();
}

void FileLoader::notifyAboutProgress() {
	_updates.fire({});
}

void FileLoader::localLoaded(
		const StorageImageSaved &result,
		const QByteArray &imageFormat,
		const QImage &imageData) {
	_localLoading = nullptr;
	if (_secretFile) {
		_secretFile->cached(OwningBytes(result.data));
		return;
	}
	if (result.data.isEmpty()) {
		_localStatus = LocalStatus::NotFound;
		start();
		return;
	}
	const auto partial = result.data.startsWith(kPartialPrefix);
	if (partial
		&& result.data.size() < _loadSize + kPartialPrefixSize) {
		_localStatus = LocalStatus::NotFound;
		if (checkForOpen()) {
			startLoadingWithPartial(result.data);
		}
		return;
	}
	if (!imageData.isNull()) {
		_imageFormat = imageFormat;
		_imageData = imageData;
	}
	finishWithBytes(partial
		? QByteArray::fromRawData(
			result.data.data() + kPartialPrefixSize,
			result.data.size() - kPartialPrefixSize)
		: result.data);
}

void FileLoader::start() {
	if (_finished
		|| (_secretFile && !_secretFile->start())
		|| tryLoadLocal()) {
		return;
	} else if (_fromCloud == LoadFromLocalOnly) {
		cancel();
		return;
	}

	if (checkForOpen()) {
		startLoading();
	}
}

bool FileLoader::checkForOpen() {
	if (_secretFile
		|| _filename.isEmpty()
		|| (_toCache != LoadToFileOnly)
		|| _fileIsOpen) {
		return true;
	}
	_fileIsOpen = _file.open(QIODevice::WriteOnly);
	if (_fileIsOpen) {
		return true;
	}
	cancel(FailureReason::FileWriteFailure);
	return false;
}

void FileLoader::loadLocal(const Storage::Cache::Key &key) {
	const auto readImage = (_locationType != AudioFileLocation);
	auto done = [=, guard = _localLoading.make_guard()](
			QByteArray &&value,
			QImage &&image,
			QByteArray &&format) mutable {
		crl::on_main(std::move(guard), [
			=,
			value = std::move(value),
			image = std::move(image),
			format = std::move(format)
		]() mutable {
			localLoaded(
				StorageImageSaved(std::move(value)),
				format,
				std::move(image));
		});
	};
	cacheDatabase(false)->get(
		key,
		[=, callback = std::move(done)](QByteArray &&value) mutable {
			if (!readImage || value.startsWith(kPartialPrefix)) {
				callback(std::move(value), {}, {});
				return;
			}
			crl::async([
				value = std::move(value),
				done = std::move(callback)
			]() mutable {
				auto read = Images::Read({ .content = value });
				done(
					std::move(value),
					std::move(read.image),
					std::move(read.format));
			});
		});
}

bool FileLoader::tryLoadLocal() {
	if (_localStatus == LocalStatus::NotFound
		|| _localStatus == LocalStatus::Loaded) {
		return false;
	} else if (_localStatus == LocalStatus::Loading) {
		return true;
	}

	if (_toCache == LoadToCacheAsWell) {
		const auto key = cacheKey();
		const auto cache = (key.low || key.high)
			? cacheDatabase(false)
			: nullptr;
		if (cache) {
			if (_secretFile) {
				_localStatus = LocalStatus::Loading;
				if (_secretFile->read(cache, key)) {
					notifyAboutProgress();
				}
				return true;
			}
			loadLocal(key);
			notifyAboutProgress();
		}
	}
	if (_localStatus != LocalStatus::NotTried) {
		return _finished;
	} else if (_localLoading) {
		_localStatus = LocalStatus::Loading;
		return true;
	}
	_localStatus = LocalStatus::NotFound;
	return false;
}

void FileLoader::cancel() {
	cancel(FailureReason::NoFailure);
}

void FileLoader::cancel(FailureReason fail) {
	if (_secretFile && _finished) {
		return;
	}
	const auto started = (currentOffset() > 0);
	if (_secretFile) {
		_cancelled = _finished = true;
		_localLoading = nullptr;
		_secretFile->cancel();
	}

	cancelHook();

	_cancelled = true;
	_finished = true;
	if (base::take(_fileIsOpen)) {
		Platform::File::CloseAndRemoveIfUnmoved(_file);
	}
	_data = QByteArray();

	const auto weak = base::make_weak(this);
	if (fail != FailureReason::NoFailure) {
		_updates.fire_error_copy({ fail, started });
	} else {
		_updates.fire_done();
	}
	if (weak) {
		_filename = QString();
		if (!_secretFile) {
			_file.setFileName(_filename);
		}
	}
}

int64 FileLoader::currentOffset() const {
	if (_secretFile) {
		return _secretFile->offset();
	}
	return (_fileIsOpen ? _file.size() : _data.size()) - _skippedBytes;
}

bool FileLoader::writeResultPart(int64 offset, bytes::const_span buffer) {
	Expects(!_finished);

	if (buffer.empty()) {
		return true;
	}
	if (_fileIsOpen) {
		auto fsize = _file.size();
		if (offset < fsize) {
			_skippedBytes -= buffer.size();
		} else if (offset > fsize) {
			_skippedBytes += offset - fsize;
		}
		_file.seek(offset);
		if (_file.write(
				reinterpret_cast<const char*>(buffer.data()),
				buffer.size()) != qint64(buffer.size())
			|| !_file.flush()) {
			cancel(FailureReason::FileWriteFailure);
			return false;
		}
		return true;
	}
	_data.reserve(offset + buffer.size());
	if (offset > _data.size()) {
		_skippedBytes += offset - _data.size();
		_data.resize(offset);
	}
	if (offset == _data.size()) {
		_data.append(reinterpret_cast<const char*>(buffer.data()), buffer.size());
	} else {
		_skippedBytes -= buffer.size();
		if (int64(offset + buffer.size()) > _data.size()) {
			_data.resize(offset + buffer.size());
		}
		const auto dst = bytes::make_detached_span(_data).subspan(
			offset,
			buffer.size());
		bytes::copy(dst, buffer);
	}
	return true;
}

QByteArray FileLoader::readLoadedPartBack(int64 offset, int size) {
	Expects(offset >= 0 && size > 0);

	if (_fileIsOpen) {
		if (_file.openMode() == QIODevice::WriteOnly) {
			_file.close();
			_fileIsOpen = _file.open(QIODevice::ReadWrite);
			if (!_fileIsOpen) {
				cancel(FailureReason::FileWriteFailure);
				return QByteArray();
			}
		}
		if (!_file.seek(offset)) {
			return QByteArray();
		}
		auto result = _file.read(size);
		return (result.size() == size) ? result : QByteArray();
	}
	return (offset + size <= _data.size())
		? _data.mid(offset, size)
		: QByteArray();
}

bool FileLoader::finalizeResult() {
	Expects(!_finished);

	if (_skippedBytes != 0) {
		cancel(FailureReason::OtherFailure);
		return false;
	}
	if (!_filename.isEmpty() && (_toCache == LoadToCacheAsWell)) {
		if (!_fileIsOpen) {
			_fileIsOpen = _file.open(QIODevice::WriteOnly);
		}
		_file.seek(0);
		if (!_fileIsOpen || _file.write(_data) != qint64(_data.size())) {
			cancel(FailureReason::FileWriteFailure);
			return false;
		}
	}
	if (_fileIsOpen && !_file.flush()) {
		cancel(FailureReason::FileWriteFailure);
		return false;
	}

	if (base::take(_fileIsOpen)) {
		if (!Platform::File::IsUnmoved(_file)) {
			_filename = QString();
		}
		_file.close();
		Platform::File::PostprocessDownloaded(
			QFileInfo(_file).absoluteFilePath());
	}
	if (_localStatus == LocalStatus::NotFound) {
		if (const auto key = fileLocationKey()) {
			if (!_filename.isEmpty()) {
				_session->local().writeFileLocation(
					*key,
					Core::FileLocation(_filename));
			}
		}
		const auto key = cacheKey();
		if ((_toCache == LoadToCacheAsWell)
			&& (_data.size() <= Storage::kMaxFileInMemory)
			&& (key.low || key.high)) {
			if (const auto cache = cacheDatabase()) {
				cache->put(
					key,
					Storage::Cache::Database::TaggedValue(
						base::duplicate((!_fullSize
							|| _data.size()
								== _fullSize)
							? _data
							: (QByteArray(kPartialPrefix)
								+ _data)),
						_cacheTag));
			}
		}
	}
	if (_decodeImageInBackground
		&& !_data.isEmpty()
		&& _loadSize >= _fullSize) {
		decodeImageAndFinish();
	} else {
		notifyFinished();
	}
	return true;
}

std::unique_ptr<FileLoader> CreateFileLoader(
		not_null<Main::Session*> session,
		const DownloadLocation &location,
		Data::FileOrigin origin,
		const QString &toFile,
		int64 loadSize,
		int64 fullSize,
		LocationType locationType,
		LoadToCacheSetting toCache,
		LoadFromCloudSetting fromCloud,
		bool autoLoading,
		uint8 cacheTag) {
	auto result = std::unique_ptr<FileLoader>();
	v::match(location.data, [&](const StorageFileLocation &data) {
		result = std::make_unique<mtpFileLoader>(
			session,
			data,
			origin,
			locationType,
			toFile,
			loadSize,
			fullSize,
			toCache,
			fromCloud,
			autoLoading,
			cacheTag);
	}, [&](const WebFileLocation &data) {
		result = std::make_unique<mtpFileLoader>(
			session,
			data,
			loadSize,
			fullSize,
			fromCloud,
			autoLoading,
			cacheTag);
	}, [&](const GeoPointLocation &data) {
		result = std::make_unique<mtpFileLoader>(
			session,
			data,
			loadSize,
			fullSize,
			fromCloud,
			autoLoading,
			cacheTag);
	}, [&](const PlainUrlLocation &data) {
		result = std::make_unique<webFileLoader>(
			session,
			data.url,
			toFile,
			fromCloud,
			autoLoading,
			cacheTag);
	}, [&](const AudioAlbumThumbLocation &data) {
		result = std::make_unique<mtpFileLoader>(
			session,
			data,
			loadSize,
			fullSize,
			fromCloud,
			autoLoading,
			cacheTag);
	}, [&](const InMemoryLocation &data) {
		result = std::make_unique<FromMemoryLoader>(
			session,
			data.bytes,
			toFile,
			loadSize,
			fullSize,
			locationType,
			toCache,
			LoadFromCloudOrLocal,
			autoLoading,
			cacheTag);
	});

	Ensures(result != nullptr);
	return result;
}
