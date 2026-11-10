/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "secret_chats/secret_chats_media.h"

#include "base/random.h"
#include "data/stickers/data_stickers_set.h"
#include "data/data_document.h"
#include "data/data_document_media.h"
#include "data/data_photo.h"
#include "data/data_session.h"
#include "main/main_session.h"
#include "secret_chats/secret_chats_instance.h"
#include "secret_chats/secret_chats_store.h"
#include "storage/localimageloader.h"
#include "ui/image/image_location.h"
#include "ui/image/image_location_factory.h"
#include "ui/image/image_prepare.h"

#include <QtCore/QBuffer>

namespace SecretChats {
namespace {

constexpr auto kMaxInlineThumbSize = 128 * 1024;
constexpr auto kMaxDimension = 10'000;
constexpr auto kThumbSide = 90;
constexpr auto kThumbQuality = 55;
constexpr auto kMaxThumbDecodeSide = 320;

[[nodiscard]] MTPDocumentAttribute ConvertVideo(
		int32 duration,
		int32 w,
		int32 h,
		bool round) {
	using Flag = MTPDdocumentAttributeVideo::Flag;
	return MTP_documentAttributeVideo(
		MTP_flags(round ? Flag::f_round_message : Flag(0)),
		MTP_double(duration),
		MTP_int(w),
		MTP_int(h),
		MTPint(),
		MTPdouble(),
		MTPstring());
}

[[nodiscard]] MTPDocumentAttribute ConvertAudio(
		bool voice,
		int32 duration,
		const QString &title,
		const QString &performer,
		const QByteArray &waveform) {
	using Flag = MTPDdocumentAttributeAudio::Flag;
	const auto flags = (voice ? Flag::f_voice : Flag(0))
		| (title.isEmpty() ? Flag(0) : Flag::f_title)
		| (performer.isEmpty() ? Flag(0) : Flag::f_performer)
		| (waveform.isEmpty() ? Flag(0) : Flag::f_waveform);
	return MTP_documentAttributeAudio(
		MTP_flags(flags),
		MTP_int(duration),
		MTP_string(title),
		MTP_string(performer),
		MTP_bytes(waveform));
}

[[nodiscard]] MTPInputStickerSet ConvertStickerSet(
		const SecretApi::MTPInputStickerSet &set) {
	return set.match([&](
			const SecretApi::MTPDinputStickerSetShortName &data) {
		return MTP_inputStickerSetShortName(
			MTP_string(qs(data.vshort_name())));
	}, [&](const SecretApi::MTPDinputStickerSetEmpty &) {
		return MTP_inputStickerSetEmpty();
	});
}

[[nodiscard]] QVector<MTPDocumentAttribute> ConvertAttributes(
		const QVector<SecretApi::MTPDocumentAttribute> &list) {
	auto result = QVector<MTPDocumentAttribute>();
	result.reserve(list.size());
	auto sticker = false;
	auto goodImageSize = false;
	for (const auto &attribute : list) {
		attribute.match([&](
				const SecretApi::
					MTPDdocumentAttributeImageSize
					&data) {
			if (data.vw().v > 0 && data.vh().v > 0) {
				goodImageSize = true;
				result.push_back(
					MTP_documentAttributeImageSize(
					MTP_int(data.vw().v),
					MTP_int(data.vh().v)));
			}
		}, [&](const SecretApi::MTPDdocumentAttributeAnimated &) {
			result.push_back(MTP_documentAttributeAnimated());
		}, [&](const SecretApi::MTPDdocumentAttributeSticker23 &) {
			sticker = true;
			result.push_back(
				MTP_documentAttributeSticker(
					MTP_flags(0),
					MTP_string(),
					MTP_inputStickerSetEmpty(),
					MTPMaskCoords()));
		}, [&](const SecretApi::MTPDdocumentAttributeSticker &data) {
			sticker = true;
			result.push_back(
				MTP_documentAttributeSticker(
					MTP_flags(0),
					MTP_string(qs(data.valt())),
					ConvertStickerSet(data.vstickerset()),
					MTPMaskCoords()));
		}, [&](const SecretApi::MTPDdocumentAttributeVideo23 &data) {
			result.push_back(
				ConvertVideo(
					data.vduration().v,
					data.vw().v,
					data.vh().v,
					false));
		}, [&](const SecretApi::MTPDdocumentAttributeVideo &data) {
			result.push_back(
				ConvertVideo(
					data.vduration().v,
					data.vw().v,
					data.vh().v,
					data.is_round_message()));
		}, [&](const SecretApi::MTPDdocumentAttributeAudio23 &data) {
			result.push_back(
				ConvertAudio(
					true,
					data.vduration().v,
					QString(),
					QString(),
					QByteArray()));
		}, [&](const SecretApi::MTPDdocumentAttributeAudio45 &data) {
			result.push_back(
				ConvertAudio(
					false,
					data.vduration().v,
					qs(data.vtitle()),
					qs(data.vperformer()),
					QByteArray()));
		}, [&](const SecretApi::MTPDdocumentAttributeAudio &data) {
			auto audio = ConvertAudio(
				data.is_voice(),
				data.vduration().v,
				qs(data.vtitle().value_or_empty()),
				qs(data.vperformer().value_or_empty()),
				data.vwaveform().value_or_empty());
			result.push_back(std::move(audio));
		}, [&](const SecretApi::MTPDdocumentAttributeFilename &data) {
			result.push_back(
				MTP_documentAttributeFilename(
					MTP_string(qs(data.vfile_name()))));
		});
	}
	if (sticker && !goodImageSize) {
		constexpr auto kDefaultStickerSide = 512;
		result.push_back(
			MTP_documentAttributeImageSize(
				MTP_int(kDefaultStickerSide),
				MTP_int(kDefaultStickerSide)));
	}
	return result;
}

[[nodiscard]] QString RewriteBadMime(const QString &mime) {
	return (mime == u"application/x-tgsticker"_q
		|| mime == u"application/x-tgsdice"_q)
		? u"application/x-bad-tgsticker"_q
		: mime;
}

struct FileFields {
	QByteArray thumb;
	int32 thumbW = 0;
	int32 thumbH = 0;
	QString mime;
	int64 size = 0;
	QByteArray key;
	QByteArray iv;
	QVector<MTPDocumentAttribute> attributes;
	QString caption;
	int32 photoW = 0;
	int32 photoH = 0;
	bool photo = false;
};

[[nodiscard]] bool ValidFileFields(
		const EnvelopeFile &file,
		const FileFields &fields) {
	return file.valid()
		&& (fields.size > 0)
		&& (fields.thumb.size() <= kMaxInlineThumbSize)
		&& (fields.thumbW >= 0)
		&& (fields.thumbH >= 0)
		&& (fields.thumbW <= kMaxDimension)
		&& (fields.thumbH <= kMaxDimension)
		&& (fields.photoW >= 0)
		&& (fields.photoH >= 0)
		&& (fields.photoW <= kMaxDimension)
		&& (fields.photoH <= kMaxDimension);
}

[[nodiscard]] std::optional<MaterializedMedia> MaterializeFile(
		not_null<Main::Session*> session,
		const EnvelopeFile &file,
		const FileFields &fields,
		TimeId date,
		SecretChatId chatId) {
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
	session->secretChats().registerFileSecret(
		file.id,
		std::move(secret),
		chatId);

	auto inlineThumb = QByteArray();
	auto thumbLocation = ImageWithLocation();
	if (!fields.thumb.isEmpty()) {
		if (!Images::FromInlineBytes(fields.thumb).isNull()) {
			inlineThumb = fields.thumb;
		} else {
			const auto image = Images::Read({
				.content = fields.thumb,
				.maxSize = {
					kMaxThumbDecodeSide,
					kMaxThumbDecodeSide
				},
			}).image;
			if (!image.isNull()) {
				thumbLocation = Images::FromImageInMemory(
					image,
					"JPG",
					fields.thumb);
			}
		}
	}

	auto result = MaterializedMedia{ .caption = fields.caption };
	if (fields.photo) {
		auto photoW = fields.photoW;
		auto photoH = fields.photoH;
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
			RewriteBadMime(fields.mime),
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

[[nodiscard]] std::optional<MaterializedMedia> MaterializeExternal(
		not_null<Main::Session*> session,
		const SecretApi::
			MTPDdecryptedMessageMediaExternalDocument &data) {
	if (!data.vid().v || !data.vdc_id().v || data.vsize().v <= 0) {
		return std::nullopt;
	}
	const auto document = session->data().document(
		data.vid().v,
		data.vaccess_hash().v,
		QByteArray(),
		data.vdate().v,
		ConvertAttributes(data.vattributes().v),
		RewriteBadMime(qs(data.vmime_type())),
		InlineImageLocation(),
		ImageWithLocation(),
		ImageWithLocation(),
		false,
		data.vdc_id().v,
		data.vsize().v);
	return MaterializedMedia{ .document = document };
}

[[nodiscard]] std::optional<FileFields> ReadFileFields(
		const SecretApi::MTPDecryptedMessageMedia &media) {
	auto fields = FileFields();
	auto unsupported = false;
	media.match([&](
		const SecretApi::MTPDdecryptedMessageMediaPhoto &data) {
		fields = {
			.thumb = qba(data.vthumb()),
			.thumbW = data.vthumb_w().v,
			.thumbH = data.vthumb_h().v,
			.size = data.vsize().v,
			.key = qba(data.vkey()),
			.iv = qba(data.viv()),
			.caption = qs(data.vcaption()),
			.photoW = data.vw().v,
			.photoH = data.vh().v,
			.photo = true,
		};
	}, [&](const SecretApi::MTPDdecryptedMessageMediaPhoto8 &data) {
		fields = {
			.thumb = qba(data.vthumb()),
			.thumbW = data.vthumb_w().v,
			.thumbH = data.vthumb_h().v,
			.size = data.vsize().v,
			.key = qba(data.vkey()),
			.iv = qba(data.viv()),
			.photoW = data.vw().v,
			.photoH = data.vh().v,
			.photo = true,
		};
	}, [&](const SecretApi::MTPDdecryptedMessageMediaDocument &data) {
		fields = {
			.thumb = qba(data.vthumb()),
			.thumbW = data.vthumb_w().v,
			.thumbH = data.vthumb_h().v,
			.mime = qs(data.vmime_type()),
			.size = int64(data.vsize().v),
			.key = qba(data.vkey()),
			.iv = qba(data.viv()),
			.attributes = ConvertAttributes(data.vattributes().v),
			.caption = qs(data.vcaption()),
		};
	}, [&](const SecretApi::MTPDdecryptedMessageMediaDocument46 &data) {
		fields = {
			.thumb = qba(data.vthumb()),
			.thumbW = data.vthumb_w().v,
			.thumbH = data.vthumb_h().v,
			.mime = qs(data.vmime_type()),
			.size = data.vsize().v,
			.key = qba(data.vkey()),
			.iv = qba(data.viv()),
			.attributes = ConvertAttributes(data.vattributes().v),
			.caption = qs(data.vcaption()),
		};
	}, [&](const SecretApi::MTPDdecryptedMessageMediaDocument8 &data) {
		fields = {
			.thumb = qba(data.vthumb()),
			.thumbW = data.vthumb_w().v,
			.thumbH = data.vthumb_h().v,
			.mime = qs(data.vmime_type()),
			.size = data.vsize().v,
			.key = qba(data.vkey()),
			.iv = qba(data.viv()),
			.attributes = { MTP_documentAttributeFilename(
				MTP_string(qs(data.vfile_name()))) },
		};
	}, [&](const SecretApi::MTPDdecryptedMessageMediaVideo &data) {
		fields = {
			.thumb = qba(data.vthumb()),
			.thumbW = data.vthumb_w().v,
			.thumbH = data.vthumb_h().v,
			.mime = qs(data.vmime_type()),
			.size = data.vsize().v,
			.key = qba(data.vkey()),
			.iv = qba(data.viv()),
			.attributes = { ConvertVideo(
				data.vduration().v,
				data.vw().v,
				data.vh().v,
				false) },
			.caption = qs(data.vcaption()),
		};
	}, [&](const SecretApi::MTPDdecryptedMessageMediaVideo23 &data) {
		fields = {
			.thumb = qba(data.vthumb()),
			.thumbW = data.vthumb_w().v,
			.thumbH = data.vthumb_h().v,
			.mime = qs(data.vmime_type()),
			.size = data.vsize().v,
			.key = qba(data.vkey()),
			.iv = qba(data.viv()),
			.attributes = { ConvertVideo(
				data.vduration().v,
				data.vw().v,
				data.vh().v,
				false) },
		};
	}, [&](const SecretApi::MTPDdecryptedMessageMediaVideo8 &data) {
		fields = {
			.thumb = qba(data.vthumb()),
			.thumbW = data.vthumb_w().v,
			.thumbH = data.vthumb_h().v,
			.mime = u"video/mp4"_q,
			.size = data.vsize().v,
			.key = qba(data.vkey()),
			.iv = qba(data.viv()),
			.attributes = { ConvertVideo(
				data.vduration().v,
				data.vw().v,
				data.vh().v,
				false) },
		};
	}, [&](const SecretApi::MTPDdecryptedMessageMediaAudio &data) {
		fields = {
			.mime = qs(data.vmime_type()),
			.size = data.vsize().v,
			.key = qba(data.vkey()),
			.iv = qba(data.viv()),
			.attributes = { ConvertAudio(
				true,
				data.vduration().v,
				QString(),
				QString(),
				QByteArray()) },
		};
	}, [&](const SecretApi::MTPDdecryptedMessageMediaAudio8 &data) {
		fields = {
			.mime = u"audio/ogg"_q,
			.size = data.vsize().v,
			.key = qba(data.vkey()),
			.iv = qba(data.viv()),
			.attributes = { ConvertAudio(
				true,
				data.vduration().v,
				QString(),
				QString(),
				QByteArray()) },
		};
	}, [&](const auto &) { unsupported = true; });
	return unsupported ? std::nullopt : std::make_optional(fields);
}

} // namespace

std::optional<MaterializedMedia> MaterializeMedia(
		not_null<Main::Session*> session,
		const EnvelopeFile &file,
		const SecretApi::MTPDecryptedMessageMedia &media,
		TimeId date,
		SecretChatId chatId) {
	const auto fields = ReadFileFields(media);
	if (!fields) {
		const auto external = (media.type()
			== SecretApi::
				mtpc_decryptedMessageMediaExternalDocument);
		if (!external) {
			return std::nullopt;
		}
		return MaterializeExternal(
			session,
			media.c_decryptedMessageMediaExternalDocument());
	}
	return MaterializeFile(session, file, *fields, date, chatId);
}

namespace {

struct InlineThumb {
	QByteArray bytes;
	int32 w = 0;
	int32 h = 0;
};

[[nodiscard]] InlineThumb MakeInlineThumb(QImage image) {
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
	const QVector<MTPDocumentAttribute> &list)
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
			result.push_back(
				SecretApi::MTP_documentAttributeSticker(
				MTP_string(qs(data.valt())),
				SecretApi::MTP_inputStickerSetEmpty()));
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
	} else if (document->isVoiceMessage()) {
		result.push_back(ConvertAudio(true, duration, {}, {}, {}));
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

	const auto thumb = OutgoingThumb(prepared);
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
		const MTPDocument &document) {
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
			ConvertAttributesToSecret(data.vattributes().v)));
}

std::optional<SecretApi::MTPDecryptedMessageMedia> BuildExternalDocument(
		not_null<DocumentData*> document) {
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
				attributes))));
}

std::shared_ptr<FilePrepareResult> PrepareExistingDocument(
		not_null<DocumentData*> document,
		const QByteArray &content,
		TextWithTags caption) {
	auto result = MakePreparedFile({
		.id = base::RandomValue<uint64>(),
		.type = SendMediaType::File,
		.caption = std::move(caption),
	});
	result->filename = document->filename();
	result->filemime = document->mimeString();
	result->filesize = content.size();
	result->content = content;

	result->document = MTP_document(
		MTP_flags(0),
		MTP_long(base::RandomValue<uint64>()),
		MTP_long(0),
		MTP_bytes(QByteArray()),
		MTP_int(document->date),
		MTP_string(document->mimeString()),
		MTP_long(content.size()),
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

QByteArray SerializeMedia(const SecretApi::MTPDecryptedMessageMedia &media) {
	auto serialized = mtpBuffer();
	media.write(serialized);
	return QByteArray(
		reinterpret_cast<const char*>(serialized.constData()),
		serialized.size() * sizeof(mtpPrime));
}

std::optional<SecretApi::MTPDecryptedMessageMedia> ParseMedia(
		const QByteArray &serialized) {
	if (serialized.isEmpty() || (serialized.size() % 4 != 0)) {
		return std::nullopt;
	}
	const auto prime = reinterpret_cast<const mtpPrime*>(
		serialized.constData());
	auto from = prime;
	const auto end = prime + serialized.size() / sizeof(mtpPrime);
	auto result = SecretApi::MTPDecryptedMessageMedia();
	if (!result.read(from, end)) {
		return std::nullopt;
	}
	return result;
}

bool MediaNeedsFile(const QByteArray &serialized) {
	const auto media = ParseMedia(serialized);
	return media && ReadFileFields(*media).has_value();
}

bool RegisterFileSecret(
		not_null<Main::Session*> session,
		uint64 fileId,
		const SecretApi::MTPDecryptedMessageMedia &media,
		SecretChatId chatId) {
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
	session->secretChats().registerFileSecret(
		fileId,
		std::move(secret),
		chatId);
	return true;
}

} // namespace SecretChats
