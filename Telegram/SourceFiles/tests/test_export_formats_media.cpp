/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "tests/test_export_formats.h"

namespace Export::Tests {

QString CheckVideoFolders(const Outputs &) {
	const auto video = MTP_documentAttributeVideo(
		MTP_flags(0),
		MTP_double(2.),
		MTP_int(512),
		MTP_int(512),
		MTPint(),
		MTPdouble(),
		MTPstring(),
		MTPVideoMessageDisplayMetadata());
	const auto sticker = MTP_documentAttributeSticker(
		MTP_flags(0),
		MTP_string(""),
		MTP_inputStickerSetEmpty(),
		MTPMaskCoords());
	const auto animated = MTP_documentAttributeAnimated();
	const auto path = [](
			const char *name,
			const char *mime,
			QVector<MTPDocumentAttribute> attributes) {
		const auto doc = DocumentFixture(
			4503,
			name,
			mime,
			1024,
			std::move(attributes));
		auto context = Data::ParseMediaContext();
		const auto parsed = Data::ParseDocument(context, doc, QString(), 0);
		return parsed.file.suggestedPath;
	};
	if (path("cat.webm", "video/webm", { sticker, video })
		!= u"stickers/cat.webm"_q) {
		return u"wrong video sticker folder"_q;
	} else if (path("loop.mp4", "video/mp4", { video, animated })
		!= u"animations/loop.mp4"_q) {
		return u"wrong animation folder"_q;
	}
	return (path("clip.mp4", "video/mp4", { video })
		== u"video_files/clip.mp4"_q)
		? QString()
		: u"wrong video folder"_q;
}

} // namespace Export::Tests
