/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "boxes/sticker_set_cover.h"

#include "chat_helpers/compose/compose_show.h"
#include "core/file_utilities.h"
#include "data/stickers/data_stickers_set.h"
#include "data/data_session.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "media/media_video_encode.h"

#include <QtCore/QBuffer>
#include <QtGui/QImageReader>
#include <QtGui/QPainter>

StickerSetCover::StickerSetCover(
	std::shared_ptr<ChatHelpers::Show> show,
	StickerSetIdentifier set,
	Fn<void(const MTPmessages_StickerSet &)> done)
: _show(std::move(show))
, _set(std::move(set))
, _done(std::move(done))
, _api(&_show->session().mtp()) {
}

void StickerSetCover::chooseImage() {
	if (_request || _upload) {
		return;
	}
	FileDialog::GetOpenPath(
		QPointer<QWidget>(_show->toastParent()),
		tr::lng_sticker_cover_change(tr::now),
		FileDialog::ImagesFilter(),
		crl::guard(this, [=](FileDialog::OpenResult &&result) {
			if (_request || _upload) {
				return;
			}
			auto reader = QImageReader();
			auto input = QBuffer(&result.remoteContent);
			if (!result.paths.empty()) {
				reader.setFileName(result.paths.front());
			} else if (!result.remoteContent.isEmpty()) {
				input.open(QIODevice::ReadOnly);
				reader.setDevice(&input);
			} else {
				return;
			}
			reader.setAutoTransform(true);
			constexpr auto kSide = 100;
			const auto size = reader.size().scaled(
				kSide,
				kSide,
				Qt::KeepAspectRatio);
			if (!size.isEmpty()) {
				reader.setScaledSize(size);
			}
			useImage(reader.read());
		}));
}

void StickerSetCover::useImage(const QImage &image) {
	if (_upload || _request) {
		return;
	}
	if (image.isNull()) {
		_show->showToast(tr::lng_bad_photo(tr::now));
		return;
	}
	constexpr auto kSide = 100;
	auto scaled = image.scaled(
		kSide,
		kSide,
		Qt::KeepAspectRatio,
		Qt::SmoothTransformation);
	scaled.setDevicePixelRatio(1);
	auto cover = QImage(kSide, kSide, QImage::Format_ARGB32_Premultiplied);
	cover.fill(Qt::transparent);
	{
		auto painter = QPainter(&cover);
		painter.drawImage(
			(kSide - scaled.width()) / 2,
			(kSide - scaled.height()) / 2,
			scaled);
	}
	auto bytes = QByteArray();
	auto output = QBuffer(&bytes);
	if (!cover.save(&output, "WEBP", 85)) {
		_show->showToast(tr::lng_bad_photo(tr::now));
		return;
	}
	_upload = std::make_unique<Api::StickerUpload>(
		&_show->session(),
		_set,
		bytes,
		cover.size(),
		QString());
	const auto ready = [=](MTPInputDocument document) {
		_upload = nullptr;
		save(document, std::nullopt);
	};
	const auto failed = [=](QString error) {
		_upload = nullptr;
		_show->showToast(error.isEmpty()
			? tr::lng_attach_failed(tr::now)
			: error);
	};
	_upload->startDocument(ready, failed);
}

void StickerSetCover::selectDocument(DocumentId id) {
	save(MTPInputDocument(), id);
}

void StickerSetCover::useAnimated(const QByteArray &bytes) {
	if (_upload || _request || bytes.isEmpty()) {
		return;
	}
	constexpr auto kMaxBytes = int64(24 * 1024);
	const auto session = &_show->session();
	crl::async([=] {
		auto source = Media::Encode::VideoSource();
		source.bytes = bytes;
		source.mode = Media::Encode::VideoSource::Mode::WebmSticker;
		source.exactSize = QSize(100, 100);
		source.fpsLimit = 15.;
		source.till = crl::time(3000);
		source.removeAudio = true;
		auto result = Media::Encode::RunWebmSticker(
			std::move(source),
			kMaxBytes);
		const auto finish = [=, result = std::move(result)]() mutable {
			if (result.empty() || result.bytes.size() > kMaxBytes) {
				_show->showToast(tr::lng_bad_video(tr::now));
				return;
			}
			_upload = std::make_unique<Api::StickerUpload>(
				session,
				_set,
				std::move(result.bytes),
				result.dimensions,
				QString(),
				Data::StickersType::Stickers,
				result.duration);
			const auto ready = [=](MTPInputDocument document) {
				_upload = nullptr;
				save(document, std::nullopt);
			};
			const auto failed = [=](QString error) {
				_upload = nullptr;
				_show->showToast(error.isEmpty()
					? tr::lng_attach_failed(tr::now)
					: error);
			};
			_upload->startDocument(ready, failed);
		};
		crl::on_main(crl::guard(this, finish));
	});
}

void StickerSetCover::useTgs(
		const QByteArray &bytes,
		QSize dimensions) {
	if (_upload || _request || bytes.isEmpty()) {
		return;
	}
	_upload = std::make_unique<Api::StickerUpload>(
		&_show->session(),
		_set,
		bytes,
		dimensions,
		QString(),
		Data::StickersType::Stickers,
		crl::time(0),
		QString(),
		u"application/x-tgsticker"_q);
	const auto ready = [=](MTPInputDocument document) {
		_upload = nullptr;
		save(document, std::nullopt);
	};
	const auto failed = [=](QString error) {
		_upload = nullptr;
		_show->showToast(error.isEmpty()
			? tr::lng_attach_failed(tr::now)
			: error);
	};
	_upload->startDocument(ready, failed);
}

void StickerSetCover::save(
		const MTPInputDocument &thumb,
		std::optional<DocumentId> emoji) {
	if (_request) {
		return;
	}
	using Flag = MTPstickers_SetStickerSetThumb::Flag;
	_request = _api.request(
		MTPstickers_SetStickerSetThumb(
			MTP_flags(emoji ? Flag::f_thumb_document_id : Flag::f_thumb),
			Data::InputStickerSet(_set),
			thumb,
			MTP_long(emoji.value_or(0)))
	).done([=](const MTPmessages_StickerSet &result) {
		_request = 0;
		if (result.type() == mtpc_messages_stickerSet) {
			auto &stickers = _show->session().data().stickers();
			const auto set = stickers.feedSetFull(
				result.c_messages_stickerSet());
			stickers.notifyUpdated(set->type());
			_show->showToast(tr::lng_sticker_cover_updated(tr::now));
			_done(result);
		}
	}).fail([=](const MTP::Error &error) {
		_request = 0;
		_show->showToast(error.type());
	}).send();
}
