/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "storage/file_download_mtproto.h"

#include "apiwrap.h"
#include "data/data_document.h"
#include "data/data_file_origin.h"
#include "data/data_session.h"
#include "main/main_session.h"
#include "mtproto/mtp_instance.h"
#include "mtproto/mtproto_config.h"
#include "secret_chats/secret_chats_instance.h"
#include "storage/cache/storage_cache_types.h"

mtpFileLoader::mtpFileLoader(
	not_null<Main::Session*> session,
	const StorageFileLocation &location,
	Data::FileOrigin origin,
	LocationType type,
	const QString &to,
	int64 loadSize,
	int64 fullSize,
	LoadToCacheSetting toCache,
	LoadFromCloudSetting fromCloud,
	bool autoLoading,
	uint8 cacheTag)
: FileLoader(
	session,
	to,
	loadSize,
	fullSize,
	type,
	toCache,
	fromCloud,
	autoLoading,
	cacheTag)
, DownloadMtprotoTask(&session->downloader(), location, origin) {
}

mtpFileLoader::mtpFileLoader(
	not_null<Main::Session*> session,
	const WebFileLocation &location,
	int64 loadSize,
	int64 fullSize,
	LoadFromCloudSetting fromCloud,
	bool autoLoading,
	uint8 cacheTag)
: FileLoader(
	session,
	QString(),
	loadSize,
	fullSize,
	UnknownFileLocation,
	LoadToCacheAsWell,
	fromCloud,
	autoLoading,
	cacheTag)
, DownloadMtprotoTask(
	&session->downloader(),
	session->serverConfig().webFileDcId,
	{ location }) {
}

mtpFileLoader::mtpFileLoader(
	not_null<Main::Session*> session,
	const GeoPointLocation &location,
	int64 loadSize,
	int64 fullSize,
	LoadFromCloudSetting fromCloud,
	bool autoLoading,
	uint8 cacheTag)
: FileLoader(
	session,
	QString(),
	loadSize,
	fullSize,
	UnknownFileLocation,
	LoadToCacheAsWell,
	fromCloud,
	autoLoading,
	cacheTag)
, DownloadMtprotoTask(
	&session->downloader(),
	session->serverConfig().webFileDcId,
	{ location }) {
}

mtpFileLoader::mtpFileLoader(
	not_null<Main::Session*> session,
	const AudioAlbumThumbLocation &location,
	int64 loadSize,
	int64 fullSize,
	LoadFromCloudSetting fromCloud,
	bool autoLoading,
	uint8 cacheTag)
: FileLoader(
	session,
	QString(),
	loadSize,
	fullSize,
	UnknownFileLocation,
	LoadToCacheAsWell,
	fromCloud,
	autoLoading,
	cacheTag)
, DownloadMtprotoTask(
	&session->downloader(),
	session->serverConfig().webFileDcId,
	{ location }) {
}

mtpFileLoader::~mtpFileLoader() {
	if (!_finished) {
		cancel();
	}
}

Data::FileOrigin mtpFileLoader::fileOrigin() const {
	return DownloadMtprotoTask::fileOrigin();
}

uint64 mtpFileLoader::objId() const {
	return DownloadMtprotoTask::objectId();
}

Storage::Cache::Database *mtpFileLoader::cacheDatabase(bool create) const {
	const auto storage = std::get_if<StorageFileLocation>(
		&location().data);
	if (!storage || storage->type() != StorageFileLocation::Type::Encrypted) {
		return FileLoader::cacheDatabase(create);
	}
	const auto remoteId = storage->encryptedRemoteId();
	return (remoteId
		&& remoteId == _session->secretChats().remoteFileId(objId()))
		? _session->data().secretChatCacheForFile(objId(), create)
		: nullptr;
}

bool mtpFileLoader::readyToRequest() const {
	return !_finished
		&& !_lastComplete
		&& (_fullSize != 0 || !haveSentRequests())
		&& (!_fullSize || _nextRequestOffset < _loadSize);
}

int64 mtpFileLoader::takeNextRequestOffset() {
	Expects(readyToRequest());

	const auto result = _nextRequestOffset;
	_nextRequestOffset += Storage::kDownloadPartSize;
	return result;
}

bool mtpFileLoader::feedPart(int64 offset, const QByteArray &bytes) {
	const auto buffer = bytes::make_span(bytes);
	if (!writeResultPart(offset, buffer)) {
		return false;
	}
	if (buffer.empty() || (buffer.size() % 1024)) { // bad next offset
		_lastComplete = true;
	}
	const auto finished = !haveSentRequests()
		&& (_lastComplete || (_fullSize && _nextRequestOffset >= _loadSize));
	if (finished) {
		removeFromQueue();
		const auto storage = std::get_if<StorageFileLocation>(
			&location().data);
		if (storage
			&& storage->type() == StorageFileLocation::Type::Encrypted
			&& !_session->secretChats().hasFileSecret(objId())) {
			const auto weak = base::make_weak(static_cast<FileLoader*>(this));
			const auto request = [weak, this]() -> SecretChats::Task<> {
				if (!weak || weak->cancelled()) {
					co_return;
				}
				const auto loaded = co_await _session->secretChats()
					.restoreFileSecret(objId());
				if (weak && !weak->cancelled()) {
					if (!loaded) {
						cancel(FailureReason::OtherFailure);
					} else if (decryptSecretFile()) {
						finalizeResult();
					}
				}
			};
			if (!_session->secretChats().enqueue(request)) {
				cancel(FailureReason::OtherFailure);
				return false;
			}
			return true;
		}
		if (!decryptSecretFile()) {
			return false;
		}
		if (!finalizeResult()) {
			return false;
		}
	} else {
		notifyAboutProgress();
	}
	return true;
}

bool mtpFileLoader::decryptSecretFile() {
	const auto storage = std::get_if<StorageFileLocation>(
		&location().data);
	if (!storage
		|| storage->type() != StorageFileLocation::Type::Encrypted) {
		return true;
	}
	const auto fail = [&](const QString &reason) {
		LOG(("SecretChats Error: file %1 decrypt failed: %2."
			).arg(
				objId()
			).arg(reason));
		cancel(FailureReason::OtherFailure);
		return false;
	};
	auto &owner = _session->secretChats();
	if (!storage->encryptedRemoteId()
		|| storage->encryptedRemoteId() != owner.remoteFileId(objId())) {
		return fail(u"unbound file"_q);
	}
	const auto secret = owner.fileSecret(objId());
	if (!secret) {
		return fail(u"no key"_q);
	}
	if (_fileIsOpen) {
		const auto size = _file.size();
		if (_skippedBytes || size < secret->size || size % 16
			|| size - secret->size >= 16) {
			return fail(u"invalid encrypted file size"_q);
		}
		const auto weak = base::make_weak(static_cast<FileLoader*>(this));
		auto part = *secret;
		for (auto offset = int64(0); offset < size;) {
			const auto length = int(
				std::min<int64>(
					Storage::kDownloadPartSize,
					size - offset));
			auto data = readLoadedPartBack(offset, length);
			if (!weak || weak->cancelled()) {
				return false;
			} else if (data.size() != length) {
				return fail(u"file read failed"_q);
			}
			part.size = std::min<int64>(length, secret->size - offset);
			const auto nextIv = data.right(16);
			if (!SecretChats::DecryptFileContentsInPlace(part, data)) {
				return fail(u"invalid encrypted part"_q);
			}
			if (offset + length < size) {
				part.iv = nextIv + data.right(16);
			}
			const auto written = _file.seek(offset)
				&& _file.write(data) == data.size();
			SecretChats::WipeAndClear(data);
			if (!written) {
				cancel(FailureReason::FileWriteFailure);
				return false;
			}
			offset += length;
		}
		if (!_file.resize(secret->size) || !_file.flush()) {
			cancel(FailureReason::FileWriteFailure);
			return false;
		}
	} else if (!SecretChats::DecryptFileContentsInPlace(*secret, _data)) {
		return fail(u"invalid encrypted file size"_q);
	}
	_fullSize = _loadSize = secret->size;
	return true;
}

void mtpFileLoader::cancelOnFail() {
	cancel(FailureReason::OtherFailure);
}

bool mtpFileLoader::setWebFileSizeHook(int64 size) {
	if (!_fullSize || _fullSize == size) {
		_fullSize = _loadSize = size;
		return true;
	}
	LOG(("MTP Error: "
		"Bad size provided by bot for webDocument: %1, real: %2"
		).arg(_fullSize
		).arg(size));
	cancel(FailureReason::OtherFailure);
	return false;
}

void mtpFileLoader::startLoading() {
	addToQueue();
}

void mtpFileLoader::startLoadingWithPartial(const QByteArray &data) {
	Expects(data.startsWith("partial:"));

	constexpr auto kPrefix = 8;
	const auto parts = (data.size() - kPrefix) / Storage::kDownloadPartSize;
	const auto use = parts * int64(Storage::kDownloadPartSize);
	if (use > 0) {
		_nextRequestOffset = use;
		feedPart(0, QByteArray::fromRawData(data.data() + kPrefix, use));
	}
	startLoading();
}

void mtpFileLoader::cancelHook() {
	cancelAllRequests();
}

Storage::Cache::Key mtpFileLoader::cacheKey() const {
	return v::match(location().data, [&](const WebFileLocation &location) {
		return Data::WebDocumentCacheKey(location);
	}, [&](const GeoPointLocation &location) {
		return Data::GeoPointCacheKey(location);
	}, [&](const StorageFileLocation &location) {
		return location.cacheKey();
	}, [&](const AudioAlbumThumbLocation &location) {
		return Data::AudioAlbumThumbCacheKey(location);
	});
}

std::optional<MediaKey> mtpFileLoader::fileLocationKey() const {
	const auto storage = std::get_if<StorageFileLocation>(&location().data);
	if (_locationType != UnknownFileLocation
		&& (!storage
			|| storage->type() != StorageFileLocation::Type::Encrypted)) {
		return mediaKey(_locationType, dcId(), objId());
	}
	return std::nullopt;
}
