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

[[nodiscard]] QString ReadCaption(const MTPstring &caption) {
	const auto prefix = caption.v.left(4 * kMaxMediaCaptionLength);
	return BoundedMediaCaption(qs(prefix));
}

struct MediaProbe {
	bool valid = false;
	bool external = false;
	bool directCovered = false;
	bool directCountdown = false;
	bool hasAttributes = false;
	bool roundVideo = false;
	bool video = false;
	bool video23 = false;
	bool animated = false;
	bool voice = false;
};

[[nodiscard]] bool SkipPrimes(
		const mtpPrime *&from,
		const mtpPrime *end,
		int count) {
	if (count < 0 || (end - from) < count) {
		return false;
	}
	from += count;
	return true;
}

[[nodiscard]] bool SkipBytes(
		const mtpPrime *&from,
		const mtpPrime *end) {
	if (from == end) {
		return false;
	}
	const auto firstPrime = uint32(*from);
	const auto last = (firstPrime & 0xFFU);
	if (last > 254U) {
		return false;
	} else if (last == 254U) {
		return SkipPrimes(from, end, 1 + int((firstPrime >> 8) + 3U) / 4);
	} else if (last > 3U) {
		return SkipPrimes(from, end, 1 + int(last - 3U + 3U) / 4);
	}
	return SkipPrimes(from, end, 1);
}

[[nodiscard]] bool TakePrime(
		const mtpPrime *&from,
		const mtpPrime *end,
		mtpPrime &value) {
	if (from == end) {
		return false;
	}
	value = *from++;
	return true;
}

[[nodiscard]] bool SkipFileLocation(
		const mtpPrime *&from,
		const mtpPrime *end) {
	auto type = mtpPrime();
	if (!TakePrime(from, end, type)) {
		return false;
	} else if (type == SecretApi::mtpc_fileLocationUnavailable) {
		return SkipPrimes(from, end, 5);
	} else if (type == SecretApi::mtpc_fileLocation) {
		return SkipPrimes(from, end, 6);
	}
	return false;
}

[[nodiscard]] bool SkipPhotoSize(
		const mtpPrime *&from,
		const mtpPrime *end) {
	auto type = mtpPrime();
	if (!TakePrime(from, end, type)) {
		return false;
	} else if (type == SecretApi::mtpc_photoStrippedSize) {
		return SkipBytes(from, end) && SkipBytes(from, end);
	} else if (type == SecretApi::mtpc_photoSizeEmpty) {
		return SkipBytes(from, end);
	} else if (type == SecretApi::mtpc_photoSize) {
		return SkipBytes(from, end)
			&& SkipFileLocation(from, end)
			&& SkipPrimes(from, end, 3);
	} else if (type == SecretApi::mtpc_photoCachedSize) {
		return SkipBytes(from, end)
			&& SkipFileLocation(from, end)
			&& SkipPrimes(from, end, 2)
			&& SkipBytes(from, end);
	}
	return false;
}

[[nodiscard]] bool SkipInputStickerSet(
		const mtpPrime *&from,
		const mtpPrime *end) {
	auto type = mtpPrime();
	if (!TakePrime(from, end, type)) {
		return false;
	} else if (type == SecretApi::mtpc_inputStickerSetShortName) {
		return SkipBytes(from, end);
	} else if (type == SecretApi::mtpc_inputStickerSetEmpty) {
		return true;
	}
	return false;
}

[[nodiscard]] bool SkipAttributes(
		const mtpPrime *&from,
		const mtpPrime *end,
		MediaProbe &probe) {
	auto type = mtpPrime();
	if (!TakePrime(from, end, type) || (type != mtpc_vector)) {
		return false;
	}
	auto countPrime = mtpPrime();
	if (!TakePrime(from, end, countPrime)) {
		return false;
	}
	const auto count = int32(countPrime);
	if (!(count >= 0)) {
		return false;
	}
	for (auto index = 0; index != count; ++index) {
		auto attributeType = mtpPrime();
		if (!TakePrime(from, end, attributeType)) {
			return false;
		} else if (attributeType
			== SecretApi::mtpc_documentAttributeImageSize) {
			if (!SkipPrimes(from, end, 2)) return false;
		} else if (attributeType
			== SecretApi::mtpc_documentAttributeAnimated) {
			probe.animated = true;
		} else if (attributeType
			== SecretApi::mtpc_documentAttributeSticker23) {
		} else if (attributeType
			== SecretApi::mtpc_documentAttributeVideo23) {
			probe.video23 = true;
			if (!SkipPrimes(from, end, 3)) return false;
		} else if (attributeType
			== SecretApi::mtpc_documentAttributeAudio23) {
			if (!SkipPrimes(from, end, 1)) return false;
		} else if (attributeType
			== SecretApi::mtpc_documentAttributeFilename) {
			if (!SkipBytes(from, end)) return false;
		} else if (attributeType
			== SecretApi::mtpc_documentAttributeAudio45) {
			if (!SkipPrimes(from, end, 1)
				|| !SkipBytes(from, end)
				|| !SkipBytes(from, end)) return false;
		} else if (attributeType
			== SecretApi::mtpc_documentAttributeSticker) {
			if (!SkipBytes(from, end)
				|| !SkipInputStickerSet(from, end)) return false;
		} else if (attributeType == SecretApi::mtpc_documentAttributeAudio) {
			auto flagsPrime = mtpPrime();
			if (!TakePrime(from, end, flagsPrime)) return false;
			const auto flags = uint32(flagsPrime);
			using AudioFlag = SecretApi::MTPDdocumentAttributeAudio::Flag;
			if ((flags & uint32(AudioFlag::f_voice)) != 0U) {
				probe.voice = true;
			}
			if (!SkipPrimes(from, end, 1)) return false;
			if ((flags & uint32(AudioFlag::f_title)) != 0U
				&& !SkipBytes(from, end)) return false;
			if ((flags & uint32(AudioFlag::f_performer)) != 0U
				&& !SkipBytes(from, end)) return false;
			if ((flags & uint32(AudioFlag::f_waveform)) != 0U
				&& !SkipBytes(from, end)) return false;
		} else if (attributeType == SecretApi::mtpc_documentAttributeVideo) {
			auto flagsPrime = mtpPrime();
			if (!TakePrime(from, end, flagsPrime)) return false;
			const auto flags = uint32(flagsPrime);
			using VideoFlag = SecretApi::MTPDdocumentAttributeVideo::Flag;
			if ((flags & uint32(VideoFlag::f_round_message)) != 0U) {
				probe.roundVideo = true;
			}
			probe.video = true;
			if (!SkipPrimes(from, end, 3)) return false;
		} else {
			return false;
		}
	}
	return true;
}

[[nodiscard]] MediaProbe ProbeMedia(const QByteArray &serialized) {
	auto probe = MediaProbe();
	if (serialized.isEmpty() || (serialized.size() % 4 != 0)) {
		return probe;
	}
	const auto primes = PrimesView(serialized);
	auto from = primes.data();
	const auto end = from + primes.size();
	const auto finish = [&]() {
		if (from == end) {
			probe.valid = true;
		} else if (probe.external
			&& SkipBytes(from, end)
			&& (from == end)) {
			probe.valid = true;
		}
		return probe;
	};
	auto type = mtpPrime();
	if (!TakePrime(from, end, type)) {
		return probe;
	}
	if (type == SecretApi::mtpc_decryptedMessageMediaEmpty) {
	} else if (type == SecretApi::mtpc_decryptedMessageMediaPhoto8) {
		probe.directCovered = true;
		if (!SkipBytes(from, end)
			|| !SkipPrimes(from, end, 5)
			|| !SkipBytes(from, end)
			|| !SkipBytes(from, end)) return MediaProbe();
	} else if (type == SecretApi::mtpc_decryptedMessageMediaVideo8) {
		probe.directCovered = true;
		probe.directCountdown = true;
		if (!SkipBytes(from, end)
			|| !SkipPrimes(from, end, 6)
			|| !SkipBytes(from, end)
			|| !SkipBytes(from, end)) return MediaProbe();
	} else if (type == SecretApi::mtpc_decryptedMessageMediaGeoPoint) {
		if (!SkipPrimes(from, end, 4)) return MediaProbe();
	} else if (type == SecretApi::mtpc_decryptedMessageMediaContact) {
		if (!SkipBytes(from, end)
			|| !SkipBytes(from, end)
			|| !SkipBytes(from, end)
			|| !SkipPrimes(from, end, 1)) return MediaProbe();
	} else if (type == SecretApi::mtpc_decryptedMessageMediaDocument8) {
		if (!SkipBytes(from, end)
			|| !SkipPrimes(from, end, 2)
			|| !SkipBytes(from, end)
			|| !SkipBytes(from, end)
			|| !SkipPrimes(from, end, 1)
			|| !SkipBytes(from, end)
			|| !SkipBytes(from, end)) return MediaProbe();
	} else if (type == SecretApi::mtpc_decryptedMessageMediaAudio8) {
		probe.directCountdown = true;
		if (!SkipPrimes(from, end, 2)
			|| !SkipBytes(from, end)
			|| !SkipBytes(from, end)) return MediaProbe();
	} else if (type == SecretApi::mtpc_decryptedMessageMediaVideo23) {
		probe.directCovered = true;
		probe.directCountdown = true;
		if (!SkipBytes(from, end)
			|| !SkipPrimes(from, end, 3)
			|| !SkipBytes(from, end)
			|| !SkipPrimes(from, end, 3)
			|| !SkipBytes(from, end)
			|| !SkipBytes(from, end)) return MediaProbe();
	} else if (type == SecretApi::mtpc_decryptedMessageMediaAudio) {
		probe.directCountdown = true;
		if (!SkipPrimes(from, end, 1)
			|| !SkipBytes(from, end)
			|| !SkipPrimes(from, end, 1)
			|| !SkipBytes(from, end)
			|| !SkipBytes(from, end)) return MediaProbe();
	} else if (type
		== SecretApi::mtpc_decryptedMessageMediaExternalDocument) {
		probe.external = true;
		probe.hasAttributes = true;
		if (!SkipPrimes(from, end, 5)
			|| !SkipBytes(from, end)
			|| !SkipPrimes(from, end, 1)
			|| !SkipPhotoSize(from, end)
			|| !SkipPrimes(from, end, 1)
			|| !SkipAttributes(from, end, probe)) return MediaProbe();
	} else if (type == SecretApi::mtpc_decryptedMessageMediaPhoto) {
		probe.directCovered = true;
		if (!SkipBytes(from, end)
			|| !SkipPrimes(from, end, 5)
			|| !SkipBytes(from, end)
			|| !SkipBytes(from, end)
			|| !SkipBytes(from, end)) return MediaProbe();
	} else if (type == SecretApi::mtpc_decryptedMessageMediaVideo) {
		probe.directCovered = true;
		probe.directCountdown = true;
		if (!SkipBytes(from, end)
			|| !SkipPrimes(from, end, 3)
			|| !SkipBytes(from, end)
			|| !SkipPrimes(from, end, 3)
			|| !SkipBytes(from, end)
			|| !SkipBytes(from, end)
			|| !SkipBytes(from, end)) return MediaProbe();
	} else if (type == SecretApi::mtpc_decryptedMessageMediaDocument46) {
		probe.hasAttributes = true;
		if (!SkipBytes(from, end)
			|| !SkipPrimes(from, end, 2)
			|| !SkipBytes(from, end)
			|| !SkipPrimes(from, end, 1)
			|| !SkipBytes(from, end)
			|| !SkipBytes(from, end)
			|| !SkipAttributes(from, end, probe)
			|| !SkipBytes(from, end)) return MediaProbe();
	} else if (type == SecretApi::mtpc_decryptedMessageMediaVenue) {
		if (!SkipPrimes(from, end, 4)
			|| !SkipBytes(from, end)
			|| !SkipBytes(from, end)
			|| !SkipBytes(from, end)
			|| !SkipBytes(from, end)) return MediaProbe();
	} else if (type == SecretApi::mtpc_decryptedMessageMediaWebPage) {
		if (!SkipBytes(from, end)) return MediaProbe();
	} else if (type == SecretApi::mtpc_decryptedMessageMediaDocument) {
		probe.hasAttributes = true;
		if (!SkipBytes(from, end)
			|| !SkipPrimes(from, end, 2)
			|| !SkipBytes(from, end)
			|| !SkipPrimes(from, end, 2)
			|| !SkipBytes(from, end)
			|| !SkipBytes(from, end)
			|| !SkipAttributes(from, end, probe)
			|| !SkipBytes(from, end)) return MediaProbe();
	} else {
		return probe;
	}
	return finish();
}

[[nodiscard]] bool ProbeCovered(const MediaProbe &probe, int32 ttl) {
	if (!(ttl > 0) || !probe.valid) {
		return false;
	}
	const auto shortTtl = !(ttl > 60);
	if (probe.directCovered) {
		return shortTtl;
	} else if (probe.hasAttributes) {
		return probe.roundVideo
			|| (shortTtl && (probe.video || probe.video23 || probe.animated));
	}
	return false;
}

[[nodiscard]] bool ProbeCountdown(const MediaProbe &probe, int32 ttl) {
	if (!(ttl > 0) || !probe.valid) {
		return false;
	}
	if (ProbeCovered(probe, ttl) || probe.directCountdown) {
		return true;
	} else if (probe.hasAttributes) {
		return probe.voice
			|| ((probe.video || probe.video23) && !probe.animated);
	}
	return false;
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
		MTPstring(),
		MTPVideoMessageDisplayMetadata()); // display_metadata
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

QString BoundedMediaCaption(const QString &caption) {
	if (caption.size() <= kMaxMediaCaptionLength) {
		return caption;
	}
	const auto last = caption.at(kMaxMediaCaptionLength - 1);
	return caption.left(kMaxMediaCaptionLength - int(last.isHighSurrogate()));
}

QString ReadViaBotName(const QByteArray &name) {
	return (name.size() <= kMaxViaBotNameLength) ? qs(name) : QString();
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
			.caption = ReadCaption(data.vcaption()),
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
			.caption = ReadCaption(data.vcaption()),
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
			.caption = ReadCaption(data.vcaption()),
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
			.caption = ReadCaption(data.vcaption()),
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

bool CoveredMedia(const QByteArray &serialized, int32 ttl) {
	return ProbeCovered(ProbeMedia(serialized), ttl);
}

bool CountdownOnOpen(const QByteArray &serialized, int32 ttl) {
	return ProbeCountdown(ProbeMedia(serialized), ttl);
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
