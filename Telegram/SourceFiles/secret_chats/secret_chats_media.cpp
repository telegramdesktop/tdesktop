/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "secret_chats/secret_chats_media.h"

#include "base/openssl_help.h"
#include "base/random.h"
#include "data/stickers/data_stickers_set.h"
#include "data/data_document.h"
#include "data/data_document_media.h"
#include "data/data_photo.h"
#include "data/data_session.h"
#include "main/main_session.h"
#include "secret_chats/secret_chats_instance.h"
#include "secret_chats/secret_chats_sticker_sets.h"
#include "secret_chats/secret_chats_store.h"
#include "storage/localimageloader.h"
#include "ui/image/image_location.h"
#include "ui/image/image_location_factory.h"
#include "ui/image/image_prepare.h"

#include <QtCore/QBuffer>
#include <QtGui/QImageReader>
#include <algorithm>
#include <gsl/gsl>

namespace SecretChats {
namespace {

constexpr auto kMaxInlineThumbSize = 128 * 1024;
constexpr auto kMaxDimension = 10'000;
constexpr auto kThumbSide = 90;
constexpr auto kThumbQuality = 55;
constexpr auto kMaxThumbDecodeSide = 320;
constexpr auto kMaxThumbDecodeArea
	= 4 * kMaxThumbDecodeSide * kMaxThumbDecodeSide;

void WipeUnsharedImagePixels(QImage &image) {
	if (image.isNull() || !image.isDetached()) {
		return;
	}
	OPENSSL_cleanse(image.bits(), size_t(image.sizeInBytes()));
}

[[nodiscard]] bool ValidFileFields(
		const EnvelopeFile &file,
		const FileFields &fields) {
	return file.valid() && (fields.size > 0);
}

[[nodiscard]] bool ValidThumbFields(const FileFields &fields) {
	return (fields.thumb.size() <= kMaxInlineThumbSize)
		&& (fields.thumbW >= 0)
		&& (fields.thumbH >= 0)
		&& (fields.thumbW <= kMaxDimension)
		&& (fields.thumbH <= kMaxDimension);
}

[[nodiscard]] QImage ReadThumb(const QByteArray &bytes) {
	auto content = bytes;
	auto buffer = QBuffer(&content);
	auto reader = QImageReader(&buffer);
	const auto size = reader.size();
	if (size.width() <= 0
		|| size.height() <= 0
		|| (qint64(
			size.width())
			* size.height()
			> kMaxThumbDecodeArea)) {
		return QImage();
	}
	const auto format = reader.format().toLower();
	if (format == "svg" || format == "svgz") {
		return QImage();
	}
	reader.setAutoTransform(true);
	const auto scaled = (size.width() > kMaxThumbDecodeSide
		|| size.height() > kMaxThumbDecodeSide)
		? size.scaled(
			{ kMaxThumbDecodeSide, kMaxThumbDecodeSide },
			Qt::KeepAspectRatio)
		: size;
	reader.setScaledSize(scaled);
	auto image = reader.read();
	if (!image.isNull()
		&& (image.width() > kMaxThumbDecodeSide
			|| image.height() > kMaxThumbDecodeSide)) {
		auto scaled = image.scaled(
			{ kMaxThumbDecodeSide, kMaxThumbDecodeSide },
			Qt::KeepAspectRatio,
			Qt::SmoothTransformation);
		WipeUnsharedImagePixels(image);
		image = std::move(scaled);
	}
	return image;
}

[[nodiscard]] std::optional<MaterializedMedia> MaterializeFile(
		not_null<Main::Session*> session,
		const EnvelopeFile &file,
		const FileFields &fields,
		TimeId date,
		SecretChatId chatId,
		TimeId destroyAt,
		Storage::details::DeletionTarget target) {
	if (!ValidFileFields(file, fields)) {
		LOG(("SecretChats Error: bad media file fields for %1."
			).arg(file.id));
		return std::nullopt;
	}
	auto secret = FileSecret{
		.key = fields.key,
		.iv = fields.iv,
		.size = fields.size,
	};
	if (!secret.valid()) {
		LOG(("SecretChats Error: bad media key for file %1.").arg(
			file.id));
		return std::nullopt;
	} else if (FileFingerprint(secret) != file.fingerprint) {
		LOG(("SecretChats Error: media fingerprint mismatch for file "
			"%1."
			).arg(file.id));
		return std::nullopt;
	}
	if (!session->secretChats().registerFileSecret(
			file.id,
			std::move(secret),
			chatId,
			target,
			destroyAt)) {
		return std::nullopt;
	}

	auto inlineThumb = QByteArray();
	auto thumbImage = QImage();
	const auto wipeThumb = gsl::finally([&] {
		WipeUnsharedImagePixels(thumbImage);
	});
	auto thumbLocation = ImageWithLocation();
	const auto useThumb = !fields.thumb.isEmpty()
		&& ValidThumbFields(fields);
	if (!useThumb && !fields.thumb.isEmpty()) {
		LOG(("SecretChats Error: dropped media thumb for %1."
			).arg(file.id));
	}
	if (useThumb) {
		if (!Images::FromInlineBytes(fields.thumb).isNull()) {
			inlineThumb = fields.thumb;
		} else {
			thumbImage = ReadThumb(fields.thumb);
			if (!thumbImage.isNull()) {
				thumbLocation = Images::FromImageInMemory(
					thumbImage,
					"JPG",
					fields.thumb);
			}
		}
	}

	auto result = MaterializedMedia{ .caption = fields.caption };
	if (fields.photo) {
		auto photoW = std::clamp(fields.photoW, 0, kMaxDimension);
		auto photoH = std::clamp(fields.photoH, 0, kMaxDimension);
		if ((!photoW || !photoH) && thumbLocation.location.valid()) {
			photoW = thumbLocation.location.width();
			photoH = thumbLocation.location.height();
		}
		const auto location = ImageWithLocation{
			.location = ImageLocation(
				DownloadLocation{ StorageFileLocation(
					file.dcId,
					session->userId(),
					MTP_inputEncryptedFileLocation(
						MTP_long(file.id),
						MTP_long(file.accessHash))) },
				photoW,
				photoH),
			.bytesCount = int(file.size),
		};
		result.photo = session->data().photo(
			file.id,
			file.accessHash,
			QByteArray(),
			date,
			file.dcId,
			false,
			inlineThumb,
			thumbLocation,
			ImageWithLocation(),
			location,
			ImageWithLocation(),
			ImageWithLocation(),
			crl::time(0),
			chatId);
	} else {
		result.document = session->data().document(
			file.id,
			file.accessHash,
			QByteArray(),
			date,
			fields.attributes,
			fields.mime,
			InlineImageLocation{ .bytes = inlineThumb },
			thumbLocation,
			ImageWithLocation(),
			false,
			file.dcId,
			file.size,
			chatId);
	}
	return result;
}

[[nodiscard]] std::optional<QString> ExternalStickerSetName(
		const SecretApi::MTPDdecryptedMessageMediaExternalDocument &data) {
	for (const auto &attribute : data.vattributes().v) {
		if (attribute.type() == SecretApi::mtpc_documentAttributeSticker) {
			const auto &sticker = attribute.c_documentAttributeSticker();
			const auto &set = sticker.vstickerset();
			if (set.type() == SecretApi::mtpc_inputStickerSetShortName) {
				const auto &named = set.c_inputStickerSetShortName();
				return qs(named.vshort_name());
			}
		}
	}
	return std::nullopt;
}

[[nodiscard]] std::optional<MaterializedMedia> MaterializeExternal(
		not_null<Main::Session*> session,
		const SecretApi::
			MTPDdecryptedMessageMediaExternalDocument &data,
		const QByteArray &reference,
		const HistoryRecord &record,
		SecretChatId chatId) {
	if (!data.vid().v || !data.vdc_id().v || data.vsize().v <= 0) {
		return std::nullopt;
	}
	const auto local = record.externalStickerVerified
		|| (record.out && !reference.isEmpty());
	if (!local) {
		if (const auto name = ExternalStickerSetName(data)) {
			auto &sets = session->secretChats().stickerSets();
			return MaterializedMedia{ .document = sets.resolve(
				*name,
				data.vid().v,
				data.vdc_id().v,
				chatId,
				{ record.msgId, record.randomId }) };
		}
	}
	if (const auto existing = session->data().documentIfExists(
		data.vid().v)) {
		if (!record.externalStickerVerified
			|| (existing->sticker() && existing->dcId() == data.vdc_id().v)) {
			return MaterializedMedia{ .document = existing };
		} else if (!existing->isNull()) {
			return std::nullopt;
		}
	}
	const auto document = session->data().document(
		data.vid().v,
		data.vaccess_hash().v,
		reference,
		data.vdate().v ? data.vdate().v : record.date,
		ConvertAttributes(data.vattributes().v),
		qs(data.vmime_type()),
		InlineImageLocation(),
		ImageWithLocation(),
		ImageWithLocation(),
		false,
		data.vdc_id().v,
		data.vsize().v);
	return MaterializedMedia{ .document = document };
}

} // namespace

std::optional<MaterializedMedia> MaterializeMedia(
		not_null<Main::Session*> session,
		const HistoryRecord &record,
		SecretChatId chatId) {
	auto reference = QByteArray();
	const auto media = ParseMedia(record.mediaTl, &reference);
	if (!media) {
		return std::nullopt;
	}
	const auto fields = ReadFileFields(*media);
	if (!fields) {
		const auto external = (media->type()
			== SecretApi::
				mtpc_decryptedMessageMediaExternalDocument);
		if (!external) {
			return std::nullopt;
		}
		return MaterializeExternal(
			session,
			media->c_decryptedMessageMediaExternalDocument(),
			reference,
			record,
			chatId);
	}
	return MaterializeFile(
		session,
		record.file,
		*fields,
		record.date,
		chatId,
		record.destroyAt,
		{ record.msgId, record.randomId });
}

namespace {

struct InlineThumb {
	QByteArray bytes;
	int32 w = 0;
	int32 h = 0;
};

[[nodiscard]] InlineThumb MakeInlineThumb(QImage image) {
	const auto wipe = gsl::finally([&] {
		WipeUnsharedImagePixels(image);
	});
	if (image.isNull()) {
		return {};
	}
	if (image.width() > kThumbSide || image.height() > kThumbSide) {
		image = image.scaled(
			kThumbSide,
			kThumbSide,
			Qt::KeepAspectRatio,
			Qt::SmoothTransformation);
	}
	auto bytes = QByteArray();
	auto buffer = QBuffer(&bytes);
	buffer.open(QIODevice::WriteOnly);
	if (!image.save(&buffer, "JPG", kThumbQuality)) {
		return {};
	}
	return { bytes, image.width(), image.height() };
}

[[nodiscard]] InlineThumb OutgoingThumb(const FilePrepareResult &prepared) {
	if (!prepared.thumb.isNull()) {
		return MakeInlineThumb(prepared.thumb);
	}
	const auto i = prepared.photoThumbs.find('y');
	const auto j = prepared.photoThumbs.find('m');
	const auto chosen = (i != end(prepared.photoThumbs))
		? i
		: (j != end(prepared.photoThumbs))
		? j
		: end(prepared.photoThumbs);
	return (chosen != end(prepared.photoThumbs))
		? MakeInlineThumb(chosen->second.image)
		: InlineThumb();
}

[[nodiscard]] auto ConvertAttributesToSecret(
	const QVector<MTPDocumentAttribute> &list,
	const QString &shortName = {})
-> QVector<SecretApi::MTPDocumentAttribute> {
	auto result = QVector<SecretApi::MTPDocumentAttribute>();
	result.reserve(list.size());
	for (const auto &attribute : list) {
		attribute.match([&](
			const MTPDdocumentAttributeImageSize &data) {
			result.push_back(
				SecretApi::MTP_documentAttributeImageSize(
					MTP_int(data.vw().v),
					MTP_int(data.vh().v)));
		}, [&](const MTPDdocumentAttributeAnimated &) {
			result.push_back(
				SecretApi::MTP_documentAttributeAnimated());
		}, [&](const MTPDdocumentAttributeSticker &data) {
			const auto set = Data::FromInputSet(data.vstickerset());
			const auto &name = shortName.isEmpty()
				? set.shortName
				: shortName;
			result.push_back(
				SecretApi::MTP_documentAttributeSticker(
					MTP_string(qs(data.valt())),
					name.isEmpty()
						? SecretApi::MTPInputStickerSet(
							SecretApi::MTP_inputStickerSetEmpty())
						: SecretApi::MTP_inputStickerSetShortName(
							MTP_string(name))));
		}, [&](const MTPDdocumentAttributeVideo &data) {
			using Flag
				= SecretApi::MTPDdocumentAttributeVideo::Flag;
			result.push_back(
				SecretApi::MTP_documentAttributeVideo(
					MTP_flags(data.is_round_message()
						? Flag::f_round_message
						: Flag(0)),
					MTP_int(int(data.vduration().v)),
					MTP_int(data.vw().v),
					MTP_int(data.vh().v)));
		}, [&](const MTPDdocumentAttributeAudio &data) {
			using Flag
				= SecretApi::MTPDdocumentAttributeAudio::Flag;
			const auto flags
				= (data.is_voice() ? Flag::f_voice : Flag(
				0))
				| (data.vtitle() ? Flag::f_title : Flag(0))
				| (data.vperformer()
					? Flag::f_performer
					: Flag(
					0))
				| (data.vwaveform() ? Flag::f_waveform : Flag(
					0));
			result.push_back(
				SecretApi::MTP_documentAttributeAudio(
				MTP_flags(flags),
				MTP_int(data.vduration().v),
				MTP_string(
					qs(
					data.vtitle().value_or_empty())),
				MTP_string(
					qs(
					data.vperformer().value_or_empty())),
				MTP_bytes(
					data.vwaveform().value_or_empty())));
		}, [&](const MTPDdocumentAttributeFilename &data) {
			result.push_back(
				SecretApi::MTP_documentAttributeFilename(
					MTP_string(qs(data.vfile_name()))));
		}, [&](const auto &) {
		});
	}
	return result;
}

[[nodiscard]] QVector<MTPDocumentAttribute> ExistingDocumentAttributes(
		not_null<DocumentData*> document) {
	auto result = QVector<MTPDocumentAttribute>();
	const auto dimensions = document->dimensions;
	const auto pushImageSize = [&] {
		if (!dimensions.isEmpty()) {
			result.push_back(
				MTP_documentAttributeImageSize(
					MTP_int(dimensions.width()),
					MTP_int(dimensions.height())));
		}
	};
	if (const auto sticker = document->sticker()) {
		result.push_back(
			MTP_documentAttributeSticker(
				MTP_flags(0),
				MTP_string(sticker->alt),
				Data::InputStickerSet(sticker->set),
				MTPMaskCoords()));
		pushImageSize();
		return result;
	}
	if (const auto name = document->filename(); !name.isEmpty()) {
		result.push_back(
			MTP_documentAttributeFilename(
			MTP_string(
			name)));
	}
	const auto duration = int32(document->duration() / 1000);
	if (document->isAnimation()) {
		if (duration > 0
			&& document->mimeString() == u"video/mp4"_q
			&& !dimensions.isEmpty()) {
			result.push_back(
				ConvertVideo(
					duration,
					dimensions.width(),
					dimensions.height(),
					false));
		}
		pushImageSize();
		result.push_back(MTP_documentAttributeAnimated());
	} else if (document->isVideoFile() || document->isVideoMessage()) {
		result.push_back(
			ConvertVideo(
				duration,
				dimensions.width(),
				dimensions.height(),
				document->isVideoMessage()));
	} else if (const auto voice = document->voice()) {
		result.push_back(
			ConvertAudio(
				true,
				duration,
				{},
				{},
				documentWaveformEncode5bit(voice->waveform)));
	} else if (const auto song = document->song()) {
		result.push_back(
			ConvertAudio(
				false,
				duration,
				song->title,
				song->performer,
				{}));
	}
	return result;
}

} // namespace

std::optional<SecretApi::MTPDecryptedMessageMedia> BuildOutgoingMedia(
		const FilePrepareResult &prepared,
		const FileSecret &secret,
		const QString &caption) {
	Expects(secret.valid());

	const auto thumb = OutgoingThumb(prepared.videoCover
		? *prepared.videoCover
		: prepared);
	if (prepared.type == SendMediaType::Photo) {
		auto width = 0;
		auto height = 0;
		prepared.photo.match(
			[&](const MTPDphoto &data) {
			for (const auto &size : data.vsizes().v) {
				size.match([&](const MTPDphotoSize &data) {
					if (data.vw().v
						* data.vh().v
						>= width
						* height) {
						width = data.vw().v;
						height = data.vh().v;
					}
				}, [](const auto &) {
				});
			}
		},
			[](const auto &) {
		});
		return SecretApi::MTP_decryptedMessageMediaPhoto(
			MTP_bytes(thumb.bytes),
			MTP_int(thumb.w),
			MTP_int(thumb.h),
			MTP_int(width),
			MTP_int(height),
			MTP_int(int(secret.size)),
			MTP_bytes(secret.key),
			MTP_bytes(secret.iv),
			MTP_string(caption));
	}
	auto attributes = QVector<SecretApi::MTPDocumentAttribute>();
	prepared.document.match([&](const MTPDdocument &data) {
		attributes = ConvertAttributesToSecret(data.vattributes().v);
	}, [](const auto &) {
	});
	return SecretApi::MTP_decryptedMessageMediaDocument(
		MTP_bytes(thumb.bytes),
		MTP_int(thumb.w),
		MTP_int(thumb.h),
		MTP_string(prepared.filemime),
		MTP_long(secret.size),
		MTP_bytes(secret.key),
		MTP_bytes(secret.iv),
		MTP_vector<SecretApi::MTPDocumentAttribute>(attributes),
		MTP_string(caption));
}

std::optional<SecretApi::MTPDecryptedMessageMedia> BuildExternalDocument(
		const MTPDocument &document,
		const QString &shortName) {
	if (document.type() != mtpc_document) {
		return std::nullopt;
	}
	const auto &data = document.c_document();
	return SecretApi::MTP_decryptedMessageMediaExternalDocument(
		MTP_long(data.vid().v),
		MTP_long(data.vaccess_hash().v),
		MTP_int(data.vdate().v),
		MTP_string(qs(data.vmime_type())),
		MTP_int(int(data.vsize().v)),
		SecretApi::MTP_photoSizeEmpty(MTP_string(QString())),
		MTP_int(data.vdc_id().v),
		MTP_vector<SecretApi::MTPDocumentAttribute>(
			ConvertAttributesToSecret(data.vattributes().v, shortName)));
}

std::optional<SecretApi::MTPDecryptedMessageMedia> BuildExternalDocument(
		not_null<DocumentData*> document,
		const QString &shortName) {
	const auto input = document->mtpInput();
	if (input.type() != mtpc_inputDocument) {
		return std::nullopt;
	}
	const auto &reference = input.c_inputDocument();
	auto attributes = ExistingDocumentAttributes(document);
	return BuildExternalDocument(
		MTP_document(
			MTP_flags(0),
			reference.vid(),
			reference.vaccess_hash(),
			reference.vfile_reference(),
			MTP_int(document->date),
			MTP_string(document->mimeString()),
			MTP_long(document->size),
			MTP_vector<MTPPhotoSize>(),
			MTPVector<MTPVideoSize>(),
			MTP_int(document->dcId()),
			MTP_vector<MTPDocumentAttribute>(
				std::move(
				attributes))),
		shortName);
}

std::shared_ptr<FilePrepareResult> PrepareExistingDocument(
		not_null<DocumentData*> document,
		QByteArray content,
		TextWithTags caption) {
	auto result = MakePreparedFile({
		.id = base::RandomValue<uint64>(),
		.type = SendMediaType::File,
		.caption = std::move(caption),
	});
	result->filename = document->filename();
	result->filemime = document->mimeString();
	result->filesize = content.size();
	result->content = std::move(content);

	result->document = MTP_document(
		MTP_flags(0),
		MTP_long(base::RandomValue<uint64>()),
		MTP_long(0),
		MTP_bytes(QByteArray()),
		MTP_int(document->date),
		MTP_string(document->mimeString()),
		MTP_long(result->filesize),
		MTP_vector<MTPPhotoSize>(),
		MTPVector<MTPVideoSize>(),
		MTP_int(0),
		MTP_vector<MTPDocumentAttribute>(
			ExistingDocumentAttributes(document)));

	if (const auto media = document->activeMediaView()) {
		if (const auto thumbnail = media->thumbnail()) {
			result->thumb = thumbnail->original();
		}
	}
	return result;
}

bool CoveredMedia(
		const SecretApi::MTPDecryptedMessageMedia &media,
		int32 ttl) {
	if (ttl <= 0) {
		return false;
	}
	const auto shortTtl = (ttl <= 60);
	const auto byAttributes
		= [&](
			const QVector<
				SecretApi::
					MTPDocumentAttribute> &attributes) {
		auto covered = false;
		for (const auto &attribute : attributes) {
			attribute.match([&](
					const SecretApi::
						MTPDdocumentAttributeVideo
						&data) {
				covered
					= covered
					|| data.is_round_message()
					|| shortTtl;
			}, [&](const SecretApi::
				MTPDdocumentAttributeVideo23 &) {
				covered = covered || shortTtl;
			}, [&](const SecretApi::
				MTPDdocumentAttributeAnimated &) {
				covered = covered || shortTtl;
			}, [](const auto &) {
			});
		}
		return covered;
	};
	return media.match([&](
			const SecretApi::MTPDdecryptedMessageMediaPhoto &) {
		return shortTtl;
	}, [&](const SecretApi::MTPDdecryptedMessageMediaPhoto8 &) {
		return shortTtl;
	}, [&](const SecretApi::MTPDdecryptedMessageMediaVideo &) {
		return shortTtl;
	}, [&](const SecretApi::MTPDdecryptedMessageMediaVideo8 &) {
		return shortTtl;
	}, [&](const SecretApi::MTPDdecryptedMessageMediaVideo23 &) {
		return shortTtl;
	}, [&](const SecretApi::MTPDdecryptedMessageMediaDocument &data) {
		return byAttributes(data.vattributes().v);
	}, [&](const SecretApi::MTPDdecryptedMessageMediaDocument46 &data) {
		return byAttributes(data.vattributes().v);
	}, [&](
			const SecretApi::
				MTPDdecryptedMessageMediaExternalDocument
			&data) {
		return byAttributes(data.vattributes().v);
	}, [](const auto &) { return false; });
}

bool CountdownOnOpen(
		const SecretApi::MTPDecryptedMessageMedia &media,
		int32 ttl) {
	if (ttl <= 0) {
		return false;
	} else if (CoveredMedia(media, ttl)) {
		return true;
	}
	const auto byAttributes = [&](
			const QVector<
				SecretApi::
					MTPDocumentAttribute> &attributes) {
		auto voice = false;
		auto video = false;
		auto animated = false;
		for (const auto &attribute : attributes) {
			attribute.match([&](
					const SecretApi::
						MTPDdocumentAttributeAudio
						&data) {
				voice = voice || data.is_voice();
			}, [&](const SecretApi::
				MTPDdocumentAttributeVideo &) {
				video = true;
			}, [&](const SecretApi::
				MTPDdocumentAttributeVideo23 &) {
				video = true;
			}, [&](const SecretApi::
				MTPDdocumentAttributeAnimated &) {
				animated = true;
			}, [](const auto &) {
			});
		}
		return voice || (video && !animated);
	};
	return media.match([](
			const SecretApi::MTPDdecryptedMessageMediaVideo &) {
		return true;
	}, [](const SecretApi::MTPDdecryptedMessageMediaVideo8 &) {
		return true;
	}, [](const SecretApi::MTPDdecryptedMessageMediaVideo23 &) {
		return true;
	}, [](const SecretApi::MTPDdecryptedMessageMediaAudio &) {
		return true;
	}, [](const SecretApi::MTPDdecryptedMessageMediaAudio8 &) {
		return true;
	}, [&](const SecretApi::MTPDdecryptedMessageMediaDocument &data) {
		return byAttributes(data.vattributes().v);
	}, [&](const SecretApi::MTPDdecryptedMessageMediaDocument46 &data) {
		return byAttributes(data.vattributes().v);
	}, [&](
			const SecretApi::
				MTPDdecryptedMessageMediaExternalDocument
			&data) {
		return byAttributes(data.vattributes().v);
	}, [](const auto &) { return false; });
}

bool MediaIsPhoto(const SecretApi::MTPDecryptedMessageMedia &media) {
	return media.match([](
		const SecretApi::MTPDdecryptedMessageMediaPhoto &) {
		return true;
	}, [](const SecretApi::MTPDdecryptedMessageMediaPhoto8 &) {
		return true;
	}, [](const auto &) { return false; });
}

QByteArray MediaThumbBytes(const SecretApi::MTPDecryptedMessageMedia &media) {
	const auto fields = ReadFileFields(media);
	return fields ? fields->thumb : QByteArray();
}

bool RegisterFileSecret(
		not_null<Main::Session*> session,
		uint64 fileId,
		const SecretApi::MTPDecryptedMessageMedia &media,
		SecretChatId chatId,
		Storage::details::DeletionTarget target) {
	const auto fields = ReadFileFields(media);
	if (!fields) {
		return false;
	}
	auto secret = FileSecret{
		.key = fields->key,
		.iv = fields->iv,
		.size = fields->size,
	};
	if (!secret.valid()) {
		return false;
	}
	return session->secretChats().registerFileSecret(
		fileId,
		std::move(secret),
		chatId,
		target);
}

} // namespace SecretChats
