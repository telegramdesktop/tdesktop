/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "secret_chats/secret_chats_media_tl.h"

#include "secret_chats/secret_chats_tl_view.h"
#include <cstring>

namespace SecretChats {
namespace {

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

constexpr auto kMaxInlineThumbSize = 128 * 1024;

[[nodiscard]] QByteArray BoundedThumb(const MTPstring &thumb) {
	return (thumb.v.size() > kMaxInlineThumbSize)
		? QByteArray()
		: qba(thumb);
}

} // namespace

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

[[nodiscard]] std::optional<FileFields> ReadFileFields(
		const SecretApi::MTPDecryptedMessageMedia &media) {
	auto fields = FileFields();
	auto unsupported = false;
	media.match([&](
		const SecretApi::MTPDdecryptedMessageMediaPhoto &data) {
		fields = {
			.thumb = BoundedThumb(data.vthumb()),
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
			.thumb = BoundedThumb(data.vthumb()),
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
			.thumb = BoundedThumb(data.vthumb()),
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
			.thumb = BoundedThumb(data.vthumb()),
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
			.thumb = BoundedThumb(data.vthumb()),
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
			.thumb = BoundedThumb(data.vthumb()),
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
			.thumb = BoundedThumb(data.vthumb()),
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
			.thumb = BoundedThumb(data.vthumb()),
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

QByteArray SerializeMedia(
		const SecretApi::MTPDecryptedMessageMedia &media,
		const QByteArray &localFileReference) {
	auto serialized = mtpBuffer();
	media.write(serialized);
	if (!localFileReference.isEmpty()) {
		Expects(media.type()
			== SecretApi::mtpc_decryptedMessageMediaExternalDocument);
		MTP_bytes(localFileReference).write(serialized);
	}
	return QByteArray(
		reinterpret_cast<const char*>(serialized.constData()),
		serialized.size() * sizeof(mtpPrime));
}

std::optional<SecretApi::MTPDecryptedMessageMedia> ParseMedia(
		const QByteArray &serialized,
		QByteArray *localFileReference) {
	if (serialized.isEmpty() || (serialized.size() % 4 != 0)) {
		return std::nullopt;
	}
	const auto primes = PrimesView(serialized);
	auto from = primes.data();
	const auto end = from + primes.size();
	auto result = SecretApi::MTPDecryptedMessageMedia();
	if (!result.read(from, end)) {
		return std::nullopt;
	}
	auto reference = MTPbytes();
	if (from != end) {
		const auto external = (result.type()
			== SecretApi::mtpc_decryptedMessageMediaExternalDocument);
		if (!external || !reference.read(from, end) || from != end) {
			return std::nullopt;
		}
	}
	if (localFileReference) {
		*localFileReference = std::move(reference.v);
	}
	return result;
}

bool MediaNeedsFile(const QByteArray &serialized) {
	if (serialized.isEmpty() || (serialized.size() % 4 != 0)) {
		return false;
	}
	auto type = uint32();
	std::memcpy(&type, serialized.constData(), sizeof(type));
	switch (type) {
	case SecretApi::mtpc_decryptedMessageMediaPhoto:
	case SecretApi::mtpc_decryptedMessageMediaPhoto8:
	case SecretApi::mtpc_decryptedMessageMediaDocument:
	case SecretApi::mtpc_decryptedMessageMediaDocument46:
	case SecretApi::mtpc_decryptedMessageMediaDocument8:
	case SecretApi::mtpc_decryptedMessageMediaVideo:
	case SecretApi::mtpc_decryptedMessageMediaVideo23:
	case SecretApi::mtpc_decryptedMessageMediaVideo8:
	case SecretApi::mtpc_decryptedMessageMediaAudio:
	case SecretApi::mtpc_decryptedMessageMediaAudio8:
		return ParseMedia(serialized).has_value();
	default:
		return false;
	}
}

} // namespace SecretChats
