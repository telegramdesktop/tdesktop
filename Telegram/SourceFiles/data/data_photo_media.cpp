/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "data/data_photo_media.h"

#include "data/data_file_origin.h"
#include "data/data_session.h"
#include "history/history.h"
#include "history/history_item.h"
#include "main/main_session.h"
#include "main/main_session_settings.h"
#include "platform/platform_file_utilities.h"
#include "storage/file_download.h"

#include <crl/crl_on_main.h>
#include <QtGui/QClipboard>
#include <QtGui/QGuiApplication>
#include <openssl/crypto.h>

namespace Data {

PhotoMedia::PhotoMedia(not_null<PhotoData*> owner)
: _owner(owner)
, _ownerWeak(
	owner->owner().secretPhotoIfExists(owner->id) == owner.get()
		? owner.get()
		: nullptr) {
}

// NB! Right now DocumentMedia can outlive Main::Session!
// In DocumentData::collectLocalData a shared_ptr is sent on_main.
// In case this is a problem the ~Gif code should be rewritten.
PhotoMedia::~PhotoMedia() {
	if (_ownerWeak) {
		crl::on_main(_ownerWeak, [weak = _ownerWeak] {
			weak->owner().removeReleasedSecretPhoto(weak.get());
		});
	}
}

void PhotoMedia::wipeBytes() {
	const auto wipe = [](QByteArray &bytes) {
		if (!bytes.isEmpty() && bytes.isDetached()) {
			OPENSSL_cleanse(bytes.data(), bytes.size());
		}
		bytes = QByteArray();
	};
	for (auto &image : _images) {
		wipe(image.bytes);
	}
	wipe(_videoBytesSmall);
	wipe(_videoBytesLarge);
}

not_null<PhotoData*> PhotoMedia::owner() const {
	return _owner;
}

Image *PhotoMedia::thumbnailInline() const {
	if (!_owner->mediaAccessible()) {
		return nullptr;
	}
	if (!_inlineThumbnail) {
		const auto bytes = _owner->inlineThumbnailBytes();
		if (!bytes.isEmpty()) {
			auto image = Images::FromInlineBytes(bytes);
			if (image.isNull()) {
				_owner->clearInlineThumbnailBytes();
			} else {
				_inlineThumbnail = std::make_unique<Image>(std::move(image));
			}
		}
	}
	return _inlineThumbnail.get();
}

Image *PhotoMedia::image(PhotoSize size) const {
	if (const auto resolved = resolveLoadedImage(size)) {
		return resolved->data.get();
	}
	return nullptr;
}

QByteArray PhotoMedia::imageBytes(PhotoSize size) const {
	if (const auto resolved = resolveLoadedImage(size)) {
		return resolved->bytes;
	}
	return QByteArray();
}

auto PhotoMedia::resolveLoadedImage(PhotoSize size) const
-> const PhotoImage * {
	if (!_owner->mediaAccessible()) {
		return nullptr;
	}
	const auto &original = _images[PhotoSizeIndex(size)];
	if (original.data) {
		if (original.goodFor >= size) {
			return &original;
		}
	}
	const auto &valid = _images[_owner->validSizeIndex(size)];
	if (valid.data.get()) {
		if (valid.goodFor >= size) {
			return &valid;
		}
	}
	return nullptr;
}

void PhotoMedia::wanted(PhotoSize size, Data::FileOrigin origin) {
	const auto index = _owner->validSizeIndex(size);
	if (!_images[index].data || _images[index].goodFor < size) {
		_owner->load(size, origin);
	}
}

QSize PhotoMedia::size(PhotoSize size) const {
	const auto index = PhotoSizeIndex(size);
	if (const auto image = _images[index].data.get()) {
		return image->size();
	}
	const auto &location = _owner->location(size);
	return { location.width(), location.height() };
}

void PhotoMedia::set(
		PhotoSize size,
		PhotoSize goodFor,
		QImage image,
		QByteArray bytes) {
	if (!_owner->mediaAccessible()) {
		return;
	}
	const auto index = PhotoSizeIndex(size);
	const auto limit = PhotoData::SideLimit();
	if (image.width() > limit || image.height() > limit) {
		image = image.scaled(
			limit,
			limit,
			Qt::KeepAspectRatio,
			Qt::SmoothTransformation);
	}
	_images[index] = PhotoImage{
		.data = std::make_unique<Image>(std::move(image)),
		.bytes = std::move(bytes),
		.goodFor = goodFor,
	};
	_owner->session().notifyDownloaderTaskFinished();
}

QByteArray PhotoMedia::videoContent(PhotoSize size) const {
	if (!_owner->mediaAccessible()) {
		return {};
	}
	const auto small = (size == PhotoSize::Small) && _owner->hasVideoSmall();
	return small ? _videoBytesSmall : _videoBytesLarge;
}

QSize PhotoMedia::videoSize(PhotoSize size) const {
	const auto &location = _owner->videoLocation(size);
	return { location.width(), location.height() };
}

void PhotoMedia::videoWanted(PhotoSize size, Data::FileOrigin origin) {
	if (videoContent(size).isEmpty()) {
		_owner->loadVideo(size, origin);
	}
}

void PhotoMedia::setVideo(PhotoSize size, QByteArray content) {
	if (!_owner->mediaAccessible()) {
		return;
	}
	const auto small = (size == PhotoSize::Small) && _owner->hasVideoSmall();
	(small ? _videoBytesSmall : _videoBytesLarge) = std::move(content);
}

bool PhotoMedia::loaded() const {
	if (!_owner->mediaAccessible()) {
		return false;
	}
	const auto index = PhotoSizeIndex(PhotoSize::Large);
	return (_images[index].data != nullptr)
		&& (_images[index].goodFor >= PhotoSize::Large);
}

float64 PhotoMedia::progress() const {
	return (_owner->uploading() || _owner->loading())
		? _owner->progress()
		: (loaded() ? 1. : 0.);
}

bool PhotoMedia::autoLoadThumbnailAllowed(not_null<PeerData*> peer) const {
	if (loaded() || _owner->cancelled()) {
		return false;
	}
	return _owner->hasExact(PhotoSize::Small)
		|| _owner->hasExact(PhotoSize::Thumbnail)
		|| AutoDownload::Should(
			_owner->session().settings().autoDownload(),
			peer,
			_owner);
}

void PhotoMedia::automaticLoad(
		FileOrigin origin,
		const HistoryItem *item) {
	if (item) {
		automaticLoad(origin, item->history()->peer);
	}
}

void PhotoMedia::automaticLoad(
		FileOrigin origin,
		not_null<PeerData*> peer) {
	if (loaded() || _owner->cancelled()) {
		return;
	}
	const auto loadFromCloud = Data::AutoDownload::Should(
		_owner->session().settings().autoDownload(),
		peer,
		_owner);
	_owner->load(
		origin,
		loadFromCloud ? LoadFromCloudOrLocal : LoadFromLocalOnly,
		true);
}

void PhotoMedia::collectLocalData(not_null<PhotoMedia*> local) {
	if (const auto image = local->_inlineThumbnail.get()) {
		_inlineThumbnail = std::make_unique<Image>(image->original());
	}
	for (auto i = 0; i != kPhotoSizeCount; ++i) {
		if (const auto image = local->_images[i].data.get()) {
			_images[i] = PhotoImage{
				.data = std::make_unique<Image>(image->original()),
				.goodFor = local->_images[i].goodFor
			};
		}
	}
}

bool PhotoMedia::saveToFile(const QString &path) {
	constexpr auto large = PhotoSize::Large;
	const auto video = videoContent(large);
	const auto bytes = video.isEmpty() ? imageBytes(large) : video;
	if (!bytes.isEmpty()) {
		auto file = QFile(path);
		if (!file.open(QIODevice::WriteOnly)
			|| file.write(bytes) != bytes.size()
			|| !file.flush()) {
			return false;
		}
		file.close();
	} else {
		const auto loaded = image(large);
		if (!loaded || !loaded->original().save(path, "JPG")) {
			return false;
		}
	}
	Platform::File::PostprocessDownloaded(
		QFileInfo(path).absoluteFilePath());
	return true;
}

bool PhotoMedia::setToClipboard() {
	constexpr auto large = PhotoSize::Large;
	if (const auto video = videoContent(large); !video.isEmpty()) {
		return false;
	}
	const auto loaded = image(large);
	if (!loaded) {
		return false;
	}
	auto fallback = loaded->original();
	if (fallback.isNull()) {
		return false;
	}
	auto mime = std::make_unique<QMimeData>();
	mime->setImageData(std::move(fallback));
	if (auto bytes = imageBytes(large); !bytes.isEmpty()) {
		mime->setData(u"image/jpeg"_q, std::move(bytes));
	}
	mime->setData(u"application/x-td-use-jpeg"_q, "1");
	QGuiApplication::clipboard()->setMimeData(mime.release());
	return true;
}

} // namespace Data
