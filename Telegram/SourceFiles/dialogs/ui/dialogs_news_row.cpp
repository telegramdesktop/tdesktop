/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "dialogs/ui/dialogs_news_row.h"

#include "api/api_news_settings.h"
#include "base/unixtime.h"
#include "core/ui_integration.h"
#include "data/stickers/data_custom_emoji.h"
#include "data/data_document.h"
#include "data/data_document_media.h"
#include "data/data_file_origin.h"
#include "data/data_media_types.h"
#include "data/data_peer.h"
#include "data/data_photo.h"
#include "data/data_photo_media.h"
#include "data/data_session.h"
#include "dialogs/dialogs_news_interests.h"
#include "dialogs/dialogs_news_translate.h"
#include "history/view/history_view_item_preview.h"
#include "history/history.h"
#include "history/history_item.h"
#include "history/history_item_components.h"
#include "iv/iv_rich_page.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "ui/chat/chat_style.h"
#include "ui/effects/ripple_animation.h"
#include "ui/effects/spoiler_mess.h"
#include "ui/image/image.h"
#include "ui/image/image_prepare.h"
#include "ui/text/format_values.h"
#include "ui/text/text_custom_emoji.h"
#include "ui/text/text_options.h"
#include "ui/text/text_utilities.h"
#include "ui/painter.h"
#include "ui/power_saving.h"

#include "styles/style_chat.h"
#include "styles/style_chat_style.h"
#include "styles/style_dialogs.h"

namespace Dialogs::Ui {
namespace {

constexpr auto kMaxLines = 3;
constexpr auto kMaxLinesWithPreview = 2;
constexpr auto kExpandedMaxLines = 10;
constexpr auto kMaxMediaRatio = 20; // the service's limit for a photo
constexpr auto kMinute = TimeId(60);
constexpr auto kHour = 60 * kMinute;
constexpr auto kDay = 24 * kHour;
constexpr auto kWeek = 7 * kDay;

using RichBlock = Iv::RichPage::Block;
using RichBlockKind = Iv::RichPage::BlockKind;

struct Thumbnail {
	Image *image = nullptr;
	bool blurred = false;
	bool loading = false;
};

[[nodiscard]] TextWithEntities RemoveInternalEmoji(TextWithEntities text) {
	const auto size = int(text.text.size());
	auto removed = std::vector<std::pair<int, int>>();
	for (const auto &entity : text.entities) {
		if (entity.type() == EntityType::CustomEmoji
			&& !Data::ParseCustomEmojiData(entity.data())) {
			const auto from = std::clamp(entity.offset(), 0, size);
			const auto till = std::clamp(
				entity.offset() + entity.length(),
				from,
				size);
			removed.emplace_back(from, till);
		}
	}
	if (removed.empty()) {
		return text;
	}
	ranges::sort(removed);
	auto result = tr::marked();
	auto kept = 0;
	for (const auto &[from, till] : removed) {
		if (from > kept) {
			result.append(Text::Mid(text, kept, from - kept));
		}
		kept = std::max(kept, till);
	}
	if (kept < size) {
		result.append(Text::Mid(text, kept));
	}
	return result;
}

[[nodiscard]] NewsPreviewMedia PhotoPreview(
		PhotoData *photo,
		FullMsgId origin,
		bool spoiler) {
	if (!photo) {
		return {};
	}
	return { .photo = photo, .origin = origin, .spoiler = spoiler };
}

[[nodiscard]] NewsPreviewMedia DocumentPreview(
		DocumentData *document,
		FullMsgId origin,
		bool spoiler) {
	if (!document || document->sticker() || document->isVideoMessage()) {
		return {};
	}
	const auto animation = document->isAnimation();
	if (!animation && !document->isVideoFile()) {
		return {};
	}
	return {
		.document = document,
		.origin = origin,
		.spoiler = spoiler,
		.duration = !animation,
	};
}

[[nodiscard]] NewsPreviewMedia OwnMediaPreview(not_null<HistoryItem*> item) {
	const auto media = item->media();
	if (!media || media->webpage()) {
		return {};
	}
	const auto origin = item->fullId();
	const auto spoiler = media->hasSpoiler();
	if (const auto photo = media->photo()) {
		return PhotoPreview(photo, origin, spoiler);
	}
	return DocumentPreview(media->document(), origin, spoiler);
}

[[nodiscard]] NewsPreviewMedia OwnBlockPreview(
		const RichBlock &block,
		FullMsgId origin) {
	if (block.kind == RichBlockKind::Photo) {
		return PhotoPreview(block.photo, origin, block.spoiler);
	} else if (block.kind == RichBlockKind::Video) {
		return DocumentPreview(block.document, origin, block.spoiler);
	} else if (block.kind != RichBlockKind::GroupedMedia) {
		return {};
	}
	for (const auto &media : block.mediaItems) {
		auto result = (media.kind == RichBlockKind::Photo)
			? PhotoPreview(media.photo, origin, media.spoiler)
			: (media.kind == RichBlockKind::Video)
			? DocumentPreview(media.document, origin, media.spoiler)
			: NewsPreviewMedia();
		if (result) {
			return result;
		}
	}
	return {};
}

[[nodiscard]] NewsPreviewMedia BlocksPreview(
	const std::vector<RichBlock> &blocks,
	FullMsgId origin);

[[nodiscard]] NewsPreviewMedia BlockPreview(
		const RichBlock &block,
		FullMsgId origin) {
	if (auto result = OwnBlockPreview(block, origin)) {
		return result;
	} else if (auto result = BlocksPreview(block.blocks, origin)) {
		return result;
	}
	for (const auto &item : block.listItems) {
		if (auto result = BlocksPreview(item.blocks, origin)) {
			return result;
		}
	}
	return {};
}

NewsPreviewMedia BlocksPreview(
		const std::vector<RichBlock> &blocks,
		FullMsgId origin) {
	for (const auto &block : blocks) {
		if (auto result = BlockPreview(block, origin)) {
			return result;
		}
	}
	return {};
}

[[nodiscard]] TextWithEntities AlbumDescription(
		const HistoryItemsList &items) {
	const auto count = int(items.size());
	const auto audio = ranges::all_of(items, [](not_null<HistoryItem*> item) {
		const auto media = item->media();
		const auto document = media ? media->document() : nullptr;
		return document && document->isAudioFile();
	});
	return audio
		? tr::lng_in_dlg_audio_count(tr::now, lt_count, count, tr::marked)
		: tr::lng_in_dlg_file_count(tr::now, lt_count, count, tr::marked);
}

[[nodiscard]] QString ItemUnavailableReason(not_null<HistoryItem*> item) {
	const auto own = item->computeUnavailableReason();
	return own.isEmpty()
		? item->history()->peer->computeUnavailableReason()
		: own;
}

[[nodiscard]] QChar::Direction DirectionAt(const QString &text, int &index) {
	const auto ch = text[index];
	if (!ch.isHighSurrogate()
		|| (index + 1 == text.size())
		|| !text[index + 1].isLowSurrogate()) {
		return ch.direction();
	}
	++index;
	return QChar::direction(QChar::surrogateToUcs4(ch, text[index]));
}

[[nodiscard]] bool IsRtlParagraph(const QString &text) {
	for (auto i = 0, size = int(text.size()); i != size; ++i) {
		switch (DirectionAt(text, i)) {
		case QChar::DirL: return false;
		case QChar::DirR:
		case QChar::DirAL: return true;
		default: break;
		}
	}
	return style::RightToLeft();
}

[[nodiscard]] bool IsAgainst(QChar::Direction direction, bool rtl) {
	switch (direction) {
	case QChar::DirL:
	case QChar::DirEN:
	case QChar::DirET: return rtl;
	case QChar::DirR:
	case QChar::DirAL: return !rtl;
	case QChar::DirAN:
	case QChar::DirLRE:
	case QChar::DirLRO:
	case QChar::DirRLE:
	case QChar::DirRLO:
	case QChar::DirPDF:
	case QChar::DirLRI:
	case QChar::DirRLI:
	case QChar::DirFSI:
	case QChar::DirPDI: return true;
	default: return false;
	}
}

[[nodiscard]] bool RunsAgainst(const QString &text, bool rtl) {
	for (auto i = 0, size = int(text.size()); i != size; ++i) {
		if (IsAgainst(DirectionAt(text, i), rtl)) {
			return true;
		}
	}
	return false;
}

[[nodiscard]] TextWithEntities ForwardedFrom(const HistoryItemsList &items) {
	const auto forwarded = items.empty()
		? nullptr
		: items.front()->Get<HistoryMessageForwarded>();
	if (!forwarded || forwarded->imported) {
		return {};
	}
	const auto sender = forwarded->originalSender;
	return Text::IconEmoji(&st::newsRowForwardIcon).append(
		Text::Semibold(st::wrap_rtl(sender
			? sender->name()
			: forwarded->originalHiddenSenderInfo->name)));
}

[[nodiscard]] TextWithEntities WithForwardedFrom(
		const HistoryItemsList &items,
		TextWithEntities text) {
	auto from = ForwardedFrom(items);
	if (from.empty()) {
		return text;
	} else if (text.empty()) {
		return from;
	}
	return tr::lng_dialogs_text_with_from(
		tr::now,
		lt_from_part,
		tr::lng_dialogs_text_from_wrapped(
			tr::now,
			lt_from,
			std::move(from),
			tr::marked),
		lt_message,
		std::move(text),
		tr::marked);
}

[[nodiscard]] NewsTranslation ComputeRowText(
		const HistoryItemsList &items,
		const QString &unavailable,
		bool preview,
		bool expanded,
		NewsTranslator *translator) {
	const auto process = [&](
			not_null<HistoryItem*> item,
			TextWithEntities text) {
		return expanded
			? NewsExpandedText(&item->history()->owner(), std::move(text))
			: NewsPreviewText(std::move(text));
	};
	const auto translate = translator && translator->enabled();
	auto result = NewsTranslation();
	auto joined = tr::marked();
	for (const auto &item : items) {
		auto text = process(item, item->originalText());
		if (text.empty()) {
			continue;
		} else if (!translate) {
			return { .text = WithForwardedFrom(items, std::move(text)) };
		}
		auto translation = translator->lookup(item);
		auto translated = process(item, std::move(translation.text));
		if (!joined.empty()) {
			joined.append(QChar('\n'));
		}
		if (translated.empty()) {
			joined.append(std::move(text));
		} else {
			joined.append(std::move(translated));
			if (!result.from) {
				result.from = translation.from;
			}
		}
		result.pending = result.pending || translation.pending;
	}
	if (!joined.empty()) {
		result.text = WithForwardedFrom(items, std::move(joined));
		return result;
	} else if (!unavailable.isEmpty()) {
		return { .text = NewsPreviewText(tr::marked(unavailable)) };
	} else if (preview || items.empty()) {
		return { .text = ForwardedFrom(items) };
	} else if (items.size() > 1) {
		return { .text = WithForwardedFrom(items, AlbumDescription(items)) };
	}
	auto text = NewsPreviewText(items.front()->toPreview({
		.hideSender = true,
		.generateImages = false,
		.ignoreGroup = true,
	}).text);
	return { .text = WithForwardedFrom(items, std::move(text)) };
}

[[nodiscard]] QString TranslationLabel(
		const NewsTranslation &translation,
		bool expanded) {
	if (translation.pending) {
		return tr::lng_news_translating(tr::now);
	} else if (!translation.from) {
		return QString();
	}
	const auto name = Dialogs::NewsLanguageName(
		Api::NewsLanguageCode(*translation.from));
	return name.isEmpty()
		? tr::lng_news_translated(tr::now)
		: expanded
		? tr::lng_news_translated_from(tr::now, lt_language, name)
		: name;
}

[[nodiscard]] std::optional<Data::PhotoSize> PhotoRequestSize(
		not_null<PhotoData*> photo) {
	using Size = Data::PhotoSize;
	const auto large = Data::PhotoSizeIndex(Size::Large);
	for (const auto size : { Size::Thumbnail, Size::Small }) {
		if (photo->existingSizeIndex(size) < large) {
			return size;
		}
	}
	return std::nullopt;
}

[[nodiscard]] Thumbnail PhotoThumbnail(
		not_null<Data::PhotoMedia*> media,
		bool expanded) {
	using Size = Data::PhotoSize;
	const auto sizes = expanded
		? std::array{ Size::Large, Size::Thumbnail }
		: std::array{ Size::Thumbnail, Size::Large };
	for (const auto size : sizes) {
		if (const auto image = media->image(size)) {
			return { .image = image };
		}
	}
	const auto photo = media->owner();
	const auto requested = PhotoRequestSize(photo);
	const auto small = media->image(Size::Small);
	return {
		.image = small ? small : media->thumbnailInline(),
		.blurred = true,
		.loading = (requested && !media->image(*requested))
			|| (expanded && photo->loading()),
	};
}

[[nodiscard]] Thumbnail DocumentThumbnail(
		not_null<Data::DocumentMedia*> media) {
	if (const auto image = media->thumbnail()) {
		return { .image = image };
	}
	return {
		.image = media->thumbnailInline(),
		.blurred = true,
		.loading = media->owner()->hasThumbnail(),
	};
}

[[nodiscard]] QSize CoverSize(QSize size, QSize outer) {
	if (size.isEmpty()) {
		return outer;
	}
	const auto scale = std::max(
		outer.width() / float64(size.width()),
		outer.height() / float64(size.height()));
	return {
		std::max(int(std::round(size.width() * scale)), outer.width()),
		std::max(int(std::round(size.height() * scale)), outer.height()),
	};
}

[[nodiscard]] bool WiderBeyondRounding(QSize a, QSize b) {
	return int64(a.width() - 1) * (b.height() - 1)
		> int64(a.height() + 1) * (b.width() + 1);
}

[[nodiscard]] QSize ExpandedFrameSize(QSize size, QSize outer) {
	const auto fills = size.isEmpty()
		|| (!WiderBeyondRounding(size, outer)
			&& !WiderBeyondRounding(outer, size));
	return fills
		? outer
		: size.scaled(outer, Qt::KeepAspectRatio).expandedTo({ 1, 1 });
}

[[nodiscard]] QSize ReducedSize(QSize size, int side) {
	return size.scaled(side, side, Qt::KeepAspectRatio).expandedTo({ 1, 1 });
}

[[nodiscard]] int ColumnHeight(QSize size, int column) {
	const auto width = int64(size.width());
	const auto height = int64(size.height());
	if (width <= 0 || height <= 0 || height > kMaxMediaRatio * width) {
		return 0;
	}
	return std::max(int((column * height + width / 2) / width), 1);
}

[[nodiscard]] int ExpandedMediaHeight(
		const NewsPreviewMedia &media,
		int column) {
	const auto photo = media.photo;
	const auto reported = photo
		? QSize(photo->width(), photo->height())
		: media.document->dimensions;
	if (const auto height = ColumnHeight(reported, column)) {
		return height;
	}
	const auto &thumbnail = photo
		? photo->location(Data::PhotoSize::Small)
		: media.document->thumbnailLocation();
	const auto fallback = ColumnHeight(
		{ thumbnail.width(), thumbnail.height() },
		column);
	return fallback ? fallback : column;
}

[[nodiscard]] NewsExpandedBody CountExpandedBody(
		const Text::String &text,
		int column,
		bool limit) {
	const auto natural = (column >= text.maxWidth());
	const auto budget = kExpandedMaxLines * text.lineHeight();
	if (!limit || (natural && text.minHeight() <= budget)) {
		return { .height = text.countHeight(column) };
	}
	const auto lines = text.countLinesGeometry(column);
	if (int(lines.size()) > kExpandedMaxLines) {
		return {
			.height = lines[kExpandedMaxLines - 1].bottom,
			.cut = true,
		};
	}
	return {
		.height = natural
			? text.minHeight()
			: lines.empty()
			? 0
			: lines.back().bottom,
	};
}

[[nodiscard]] NewsExpandedLayout ComputeExpandedLayout(
		const NewsRowMetrics &metrics,
		int column,
		int textHeight,
		int mediaHeight,
		bool duration,
		bool label,
		bool more) {
	const auto &padding = st::newsRowPadding;
	const auto left = st::defaultDialogRow.nameLeft;
	const auto userpic = st::defaultDialogRow.photoSize;
	const auto labelTop = padding.top() + metrics.textTop;
	const auto header = padding.top()
		+ metrics.header
		+ (label ? metrics.textTop : 0);
	const auto textTop = header + st::newsRowTextSkip;
	auto result = NewsExpandedLayout{
		.userpic = QRect(padding.left(), padding.top(), userpic, userpic),
		.label = label
			? QRect(left, labelTop, column, metrics.header)
			: QRect(),
		.text = QRect(left, textTop, column, textHeight),
	};
	auto bottom = textHeight ? (textTop + textHeight) : header;
	if (more) {
		const auto top = bottom + st::newsRowTextSkip;
		const auto height = st::normalFont->height;
		result.more = QRect(left, top, column, height);
		bottom = top + height;
	}
	const auto shrink = more ? (st::newsRowTextSkip + st::lineWidth) : 0;
	if (mediaHeight) {
		const auto top = textHeight
			? (bottom + padding.top() - shrink)
			: textTop;
		const auto badge = st::normalFont->height
			+ 2 * st::msgDateImgPadding.y()
			+ 2 * st::msgDateImgDelta;
		const auto slot = duration
			? std::max(mediaHeight, badge)
			: mediaHeight;
		result.media = QRect(left, top, column, mediaHeight);
		result.mediaSlot = QRect(left, top, column, slot);
		bottom = top + slot;
	}
	result.height = std::max(padding.top() + userpic, bottom)
		+ padding.bottom()
		- (mediaHeight ? 0 : shrink);
	return result;
}

[[nodiscard]] QImage PrepareSpoilerThumbnail(
		not_null<const Image*> image,
		QSize size,
		bool expanded) {
	const auto ratio = style::DevicePixelRatio();
	const auto chatsListRadius = st::newsRowSpoilerBlurBaseRadius * ratio;
	const auto blur = chatsListRadius
		* std::min(size.width(), size.height())
		/ st::dialogsMiniPreview;
	if (blur < 1) {
		return QImage();
	}
	const auto frame = expanded
		? ExpandedFrameSize(image->size(), size)
		: CoverSize(image->size(), size);
	auto result = Images::Prepare(
		image->original(),
		frame * ratio,
		{
			.options = Images::Option::TransparentBackground,
			.outer = size,
		});
	if (result.width() <= blur || result.height() <= blur) {
		return QImage();
	}
	result = Images::BlurLargeImage(std::move(result), blur);
	if (!expanded) {
		result = Images::Round(std::move(result), ImageRoundRadius::Small);
	}
	result.setDevicePixelRatio(ratio);
	return result;
}

void FadeLineEnd(QImage &cache, int column, int extra, bool rtl) {
	const auto ratio = cache.devicePixelRatio();
	const auto height = int(std::ceil(cache.height() / ratio));
	const auto fade = std::min(st::newsRowFadeWidth, column);
	const auto from = rtl ? (extra + fade) : (column - fade);
	const auto till = rtl ? extra : column;
	auto gradient = QLinearGradient(from, 0, till, 0);
	gradient.setStops({
		{ 0., QColor(0, 0, 0, 255) },
		{ 1., QColor(0, 0, 0, 0) },
	});
	auto p = QPainter(&cache);
	p.setCompositionMode(QPainter::CompositionMode_DestinationIn);
	p.fillRect(QRect(rtl ? 0 : column, 0, extra, height), Qt::transparent);
	p.fillRect(QRect(std::min(from, till), 0, fade, height), gradient);
}

void FadeInkEnd(QImage &cache, int column, int line, bool rtl) {
	Expects(cache.format() == QImage::Format_ARGB32_Premultiplied);

	const auto ratio = cache.devicePixelRatio();
	const auto width = std::min(int(column * ratio), cache.width());
	const auto height = std::min(int(line * ratio), cache.height());
	auto left = width;
	auto right = 0;
	for (auto y = 0; y != height; ++y) {
		const auto row = reinterpret_cast<const QRgb*>(cache.constScanLine(y));
		for (auto x = 0; x != left; ++x) {
			if (qAlpha(row[x])) {
				left = x;
				break;
			}
		}
		for (auto x = width; x > right; --x) {
			if (qAlpha(row[x - 1])) {
				right = x;
				break;
			}
		}
	}
	if (left >= right) {
		return;
	}
	const auto band = std::min(
		int(st::newsRowFadeWidth * ratio),
		right - left);
	const auto start = rtl ? left : (right - band);
	const auto from = rtl ? (left + band) : start;
	const auto till = rtl ? (left + 0.5) : (right - 0.5);
	auto gradient = QLinearGradient(from / ratio, 0., till / ratio, 0.);
	gradient.setStops({
		{ 0., QColor(0, 0, 0, 255) },
		{ 1., QColor(0, 0, 0, 0) },
	});
	auto p = QPainter(&cache);
	p.setCompositionMode(QPainter::CompositionMode_DestinationIn);
	p.fillRect(
		QRectF(start / ratio, 0., band / ratio, height / ratio),
		gradient);
}

[[nodiscard]] QRect ShortThumbRect(const NewsRowMetrics &metrics, int width) {
	const auto &padding = st::newsRowPadding;
	const auto side = metrics.thumb;
	return QRect(width - padding.right() - side, padding.top(), side, side);
}

void PaintDuration(
		QPainter &p,
		QRect thumb,
		int outerWidth,
		not_null<DocumentData*> document,
		bool clipped) {
	const auto &font = st::normalFont;
	const auto padding = st::msgDateImgPadding;
	const auto text = FormatDurationText(document->duration() / 1000);
	const auto width = font->width(text) + 2 * padding.x();
	const auto height = font->height + 2 * padding.y();
	const auto left = thumb.x() + thumb.width() - st::msgDateImgDelta - width;
	const auto badge = style::rtlrect(
		left,
		thumb.y() + thumb.height() - st::msgDateImgDelta - height,
		width,
		height,
		outerWidth);
	const auto clip = clipped && (left < thumb.x());
	if (clip) {
		p.save();
		p.setClipRect(style::rtlrect(thumb, outerWidth), Qt::IntersectClip);
	}
	{
		auto hq = PainterHighQualityEnabler(p);
		const auto radius = height / 2;
		p.setPen(Qt::NoPen);
		p.setBrush(st::msgDateImgBg);
		p.drawRoundedRect(badge, radius, radius);
	}
	p.setFont(font);
	p.setPen(st::msgDateImgFg);
	p.drawText(
		badge.x() + padding.x(),
		badge.y() + padding.y() + font->ascent,
		text);
	if (clip) {
		p.restore();
	}
}

[[nodiscard]] Thumbnail PreviewThumbnail(
		Data::PhotoMedia *photo,
		Data::DocumentMedia *document,
		bool expanded) {
	return photo
		? PhotoThumbnail(photo, expanded)
		: document
		? DocumentThumbnail(document)
		: Thumbnail();
}

void ValidatePreviewMedia(
		const NewsPreviewMedia &preview,
		std::shared_ptr<Data::PhotoMedia> &photoMedia,
		std::shared_ptr<Data::DocumentMedia> &documentMedia) {
	if (const auto photo = preview.photo) {
		if (!photoMedia) {
			photoMedia = photo->createMediaView();
			if (const auto size = PhotoRequestSize(photo)) {
				photoMedia->wanted(*size, preview.origin);
			}
		}
	} else if (const auto document = preview.document) {
		if (!documentMedia) {
			documentMedia = document->createMediaView();
			if (document->hasThumbnail()) {
				documentMedia->thumbnailWanted(preview.origin);
			}
		}
	}
}

void PaintThumbBackground(QPainter &p, QRect rect, int radius) {
	auto hq = PainterHighQualityEnabler(p);
	p.setPen(Qt::NoPen);
	p.setBrush(st::newsRowThumbBg);
	p.drawRoundedRect(rect, radius, radius);
}

void PaintExpandedImage(
		QPainter &p,
		QRect rect,
		not_null<Image*> image,
		bool blurred,
		int side,
		const QImage *cover) {
	const auto size = rect.size();
	const auto frame = ExpandedFrameSize(image->size(), size);
	const auto target = QRect(
		rect.x() + (size.width() - frame.width()) / 2,
		rect.y() + (size.height() - frame.height()) / 2,
		frame.width(),
		frame.height());
	const auto round = st::roundRadiusLarge;
	auto clip = QPainterPath();
	clip.addRoundedRect(rect, round, round);
	auto hq = PainterHighQualityEnabler(p);
	p.save();
	p.setClipPath(clip, Qt::IntersectClip);
	if (cover) {
		p.drawImage(rect, *cover);
	} else if (blurred) {
		const auto args = Images::PrepareArgs().blurred();
		p.drawPixmap(
			target,
			image->pixSingle(ReducedSize(frame, side), args));
	} else {
		p.drawImage(target, image->original());
	}
	p.restore();
}

[[nodiscard]] bool PaintExpandedPreview(
		QPainter &p,
		const NewsPreviewMedia &preview,
		std::shared_ptr<Data::PhotoMedia> &photoMedia,
		std::shared_ptr<Data::DocumentMedia> &documentMedia,
		QRect media,
		QRect slot,
		int side,
		int outerWidth,
		QRect clip,
		PeerData *peer,
		Fn<const QImage&(not_null<Image*> image, QSize size)> cover,
		Fn<void(QRect rect)> overlay) {
	if (!style::rtlrect(slot, outerWidth).intersects(clip)) {
		return PreviewThumbnail(
			photoMedia.get(),
			documentMedia.get(),
			true).loading;
	}
	ValidatePreviewMedia(preview, photoMedia, documentMedia);
	const auto photo = preview.photo;
	if (photo
		&& !preview.spoiler
		&& PhotoRequestSize(photo) != Data::PhotoSize::Thumbnail) {
		if (peer) {
			photoMedia->automaticLoad(preview.origin, peer);
		} else if (!photoMedia->loaded() && !photo->cancelled()) {
			photo->load(preview.origin, LoadFromCloudOrLocal, true);
		}
	}
	const auto rect = style::rtlrect(media, outerWidth);
	const auto thumbnail = PreviewThumbnail(
		photoMedia.get(),
		documentMedia.get(),
		true);
	PaintThumbBackground(p, rect, st::roundRadiusLarge);
	if (const auto image = thumbnail.image) {
		PaintExpandedImage(
			p,
			rect,
			image,
			thumbnail.blurred,
			side,
			preview.spoiler ? &cover(image, rect.size()) : nullptr);
	}
	if (preview.spoiler) {
		overlay(rect);
	}
	if (preview.duration) {
		PaintDuration(p, slot, outerWidth, preview.document, true);
	}
	return thumbnail.loading;
}

} // namespace

TextWithEntities NewsPreviewText(TextWithEntities text) {
	auto result = Text::Filtered(
		RemoveInternalEmoji(std::move(text)),
		{ EntityType::Spoiler, EntityType::StrikeOut });
	TextUtilities::Trim(result);
	return result;
}

TextWithEntities NewsExpandedText(
		not_null<Data::Session*> owner,
		TextWithEntities text) {
	auto result = RemoveInternalEmoji(std::move(text));
	const auto unresolved = [&](const EntityInText &entity) {
		return (entity.type() == EntityType::CustomEmoji)
			&& !owner->document(
				Data::ParseCustomEmojiData(entity.data()))->sticker();
	};
	result.entities.erase(
		ranges::remove_if(result.entities, unresolved),
		result.entities.end());
	for (auto &entity : result.entities) {
		if (entity.type() == EntityType::Blockquote
			&& !entity.data().isEmpty()) {
			entity = EntityInText(
				EntityType::Blockquote,
				entity.offset(),
				entity.length());
		} else if (entity.type() == EntityType::FormattedDate) {
			const auto [date, flags] = DeserializeFormattedDateData(
				entity.data());
			if (flags & FormattedDateFlag::Relative) {
				entity = EntityInText(
					EntityType::FormattedDate,
					entity.offset(),
					entity.length(),
					SerializeFormattedDateData(
						date,
						(FormattedDateFlag::ShortDate
							| FormattedDateFlag::ShortTime)));
			}
		}
	}
	TextUtilities::Trim(result);
	return result;
}

NewsPreviewMedia FindNewsPreviewMedia(const HistoryItemsList &items) {
	for (const auto &item : items) {
		if (auto result = OwnMediaPreview(item)) {
			return result;
		}
	}
	for (const auto &item : items) {
		if (const auto page = item->richPage()) {
			if (auto result = BlocksPreview(page->blocks, item->fullId())) {
				return result;
			}
		}
	}
	return {};
}

bool NewsItemAvailable(not_null<HistoryItem*> item) {
	return ItemUnavailableReason(item).isEmpty();
}

QString FormatNewsTime(TimeId date, TimeId now, TimeId *changes) {
	const auto passed = std::max(now - date, TimeId(0));
	const auto period = (passed < kHour)
		? kMinute
		: (passed < kDay)
		? kHour
		: kDay;
	if (changes) {
		*changes = (passed < kWeek)
			? (date + (passed / period + 1) * period)
			: TimeId(0);
	}
	if (passed < kMinute) {
		return tr::lng_news_now(tr::now);
	} else if (passed < kHour) {
		return tr::lng_minutes_tiny(tr::now, lt_count, passed / kMinute);
	} else if (passed < kDay) {
		return tr::lng_hours_tiny(tr::now, lt_count, passed / kHour);
	} else if (passed < kWeek) {
		return tr::lng_days_tiny(tr::now, lt_count, passed / kDay);
	}
	return QLocale().toString(
		base::unixtime::parse(date).date(),
		QLocale::ShortFormat);
}

int NewsRowHeaderHeight() {
	return std::max(
		Emoji::GetCustomSizeNormal(),
		st::semiboldTextStyle.font->height);
}

NewsRowMetrics CountNewsRowMetrics() {
	const auto userpic = Emoji::GetCustomSizeNormal();
	const auto header = NewsRowHeaderHeight();
	const auto line = st::dialogsTextStyle.font->height;
	const auto textTop = header + st::newsRowTextSkip;
	return {
		.userpic = userpic,
		.header = header,
		.line = line,
		.textTop = textTop,
		.thumb = textTop + kMaxLinesWithPreview * line,
	};
}

NewsLabelHeader CountNewsLabelHeader(
		const NewsRowMetrics &metrics,
		int column,
		int nameMaxWidth,
		int labelWidth,
		bool expanded) {
	const auto skip = st::newsRowHeaderSkip;
	const auto left = expanded
		? st::defaultDialogRow.nameLeft
		: st::newsRowPadding.left();
	const auto nameLeft = expanded
		? left
		: (left + metrics.userpic + skip);
	const auto right = left + column;
	const auto available = std::max(
		right - nameLeft - skip - labelWidth,
		0);
	const auto nameWidth = std::min(nameMaxWidth, available);
	return {
		.nameLeft = nameLeft,
		.nameWidth = nameWidth,
		.labelLeft = nameLeft + nameWidth + skip,
		.right = right,
	};
}

NewsTextDirection SetNewsShortText(
		Text::String &text,
		const TextWithEntities &value,
		Fn<void()> repaint) {
	text.setMarkedText(
		st::dialogsTextStyle,
		value,
		DialogTextOptions(),
		{ .repaint = std::move(repaint) });
	const auto parsed = text.toString();
	const auto rtl = IsRtlParagraph(parsed);
	return { .rtl = rtl, .mixed = RunsAgainst(parsed, rtl) };
}

void SetNewsExpandedText(
		Text::String &text,
		const TextWithEntities &value,
		not_null<Main::Session*> session,
		Fn<void()> repaint) {
	text.setMarkedText(
		st::messageTextStyle,
		value,
		ItemTextDefaultOptions(),
		Core::TextContext({
			.session = session,
			.repaint = std::move(repaint),
		}));
}

NewsShortLayout CountNewsShortLayout(
		const Text::String &text,
		const NewsRowMetrics &metrics,
		int width,
		bool preview) {
	const auto &padding = st::newsRowPadding;
	const auto maxLines = preview ? kMaxLinesWithPreview : kMaxLines;
	const auto column = width
		- padding.left()
		- padding.right()
		- (preview ? (metrics.thumb + st::newsRowThumbSkip) : 0);
	auto result = NewsShortLayout{
		.column = std::max(column, 0),
		.preview = preview,
	};
	if (column > 0 && !text.isEmpty()) {
		auto elided = false;
		const auto geometry = Text::GeometryDescriptor{
			.layout = [=](int line) {
				return Text::LineGeometry{
					.width = column,
					.elided = (line == maxLines - 1),
				};
			},
			.outElided = &elided,
		};
		const auto request = Text::String::DimensionsRequest{
			.lineWidths = true,
			.reserve = maxLines,
		};
		const auto counted = text.countDimensions(geometry, request);
		result.lines = std::min(int(counted.lineWidths.size()), maxLines);
		result.overflow = elided;
	}
	const auto content = result.lines
		? (metrics.textTop + result.lines * metrics.line)
		: metrics.header;
	result.height = padding.top()
		+ std::max(content, preview ? metrics.thumb : 0)
		+ padding.bottom();
	return result;
}

NewsExpandedLayout CountNewsExpandedLayout(
		const Text::String &text,
		const NewsRowMetrics &metrics,
		int width,
		const NewsPreviewMedia &preview,
		bool label,
		bool limit,
		std::optional<NewsExpandedBody> natural) {
	const auto column = width
		- st::defaultDialogRow.nameLeft
		- st::newsRowPadding.right();
	const auto shown = (column > 0);
	const auto body = (!shown || text.isEmpty())
		? NewsExpandedBody()
		: (natural && column >= text.maxWidth())
		? *natural
		: CountExpandedBody(text, column, limit);
	return ComputeExpandedLayout(
		metrics,
		std::max(column, 0),
		body.height,
		(shown && preview) ? ExpandedMediaHeight(preview, column) : 0,
		preview.duration,
		label,
		body.cut);
}

void PaintNewsShortText(
		QPainter &p,
		const Text::String &text,
		const NewsRowMetrics &metrics,
		const NewsShortLayout &layout,
		NewsTextDirection direction,
		const NewsShortTextContext &context) {
	if (!layout.lines) {
		return;
	}
	const auto column = layout.column;
	const auto rect = style::rtlrect(
		st::newsRowPadding.left(),
		st::newsRowPadding.top() + metrics.textTop,
		column,
		layout.lines * metrics.line,
		context.width);
	const auto paused = context.paused
		|| PowerSaving::On(PowerSaving::kChatSpoiler);
	p.setPen(st::windowFg);
	if (!layout.overflow) {
		text.draw(p, {
			.position = rect.topLeft(),
			.availableWidth = column,
			.palette = &st::newsRowTextPalette,
			.spoiler = Text::DefaultSpoilerCache(),
			.now = context.now,
			.pausedSpoiler = paused,
			.useFullWidth = true,
		});
		return;
	}
	const auto cache = context.lineCache;
	if (!cache->isNull()
		&& cache->devicePixelRatio() != style::DevicePixelRatio()) {
		*cache = QImage();
	}
	// WHY: the renderer's ellipsis takes the direction of the letter it
	// follows, so only one-direction text is elided a fade past the column,
	// where the mask erases it; mixed text wraps and fades where its ink ends.
	const auto mixed = direction.mixed;
	const auto extra = mixed
		? 0
		: (st::dialogsTextStyle.font->elidew + st::newsRowFadeWidth);
	const auto rtl = direction.rtl;
	const auto lineHeight = metrics.line;
	const auto last = (layout.preview ? kMaxLinesWithPreview : kMaxLines) - 1;
	const auto postprocess = Text::LinePostprocess{
		.method = [=](int line) -> Fn<void(QImage&)> {
			if (line != last) {
				return nullptr;
			}
			return [=](QImage &image) {
				if (mixed) {
					FadeInkEnd(image, column, lineHeight, rtl);
				} else {
					FadeLineEnd(image, column, extra, rtl);
				}
			};
		},
		.cache = cache,
	};
	const auto paint = Text::PaintContext{
		.position = rect.topLeft(),
		.availableWidth = column,
		.geometry = {
			.layout = [=](int line) {
				return (line < last)
					? Text::LineGeometry{ .width = column }
					: Text::LineGeometry{
						.left = rtl ? -extra : 0,
						.width = column + extra,
						.elided = !mixed,
					};
			},
		},
		.palette = &st::newsRowTextPalette,
		.spoiler = Text::DefaultSpoilerCache(),
		.now = context.now,
		.pausedSpoiler = paused,
		.linePostprocess = &postprocess,
	};
	p.save();
	p.setClipRect(rect, Qt::IntersectClip);
	text.draw(p, paint);
	p.restore();
}

void PaintNewsExpandedText(
		QPainter &p,
		const Text::String &text,
		QRect rect,
		const NewsExpandedTextContext &context) {
	const auto body = style::rtlrect(rect, context.width);
	const auto clip = body.intersected(context.clip);
	if (clip.isEmpty()) {
		return;
	}
	const auto chat = context.chatStyle;
	p.setPen(st::windowFg);
	text.draw(p, {
		.position = body.topLeft(),
		.availableWidth = body.width(),
		.clip = clip,
		.palette = &st::newsRowTextPalette,
		.pre = chat->messageStyle(false, false).preCache.get(),
		.blockquote = chat->coloredQuoteCache(false, context.colorIndex),
		.colors = chat->highlightColors(),
		.spoiler = Text::DefaultSpoilerCache(),
		.now = context.now,
		.pausedEmoji = context.paused
			|| PowerSaving::On(PowerSaving::kEmojiChat),
		.pausedSpoiler = context.paused
			|| PowerSaving::On(PowerSaving::kChatSpoiler),
		.useFullWidth = true,
	});
}

void PaintNewsShortPreview(
		QPainter &p,
		const NewsRowMetrics &metrics,
		int outerWidth,
		QImage image,
		DocumentData *video) {
	const auto thumb = ShortThumbRect(metrics, outerWidth);
	const auto rect = style::rtlrect(thumb, outerWidth);
	PaintThumbBackground(p, rect, st::roundRadiusSmall);
	if (!image.isNull()) {
		p.drawImage(
			rect.topLeft(),
			Images::Round(std::move(image), ImageRoundRadius::Small));
	}
	if (video) {
		PaintDuration(p, thumb, outerWidth, video, false);
	}
}

bool PaintNewsExpandedPreview(
		QPainter &p,
		const NewsPreviewMedia &preview,
		std::shared_ptr<Data::PhotoMedia> &photoMedia,
		std::shared_ptr<Data::DocumentMedia> &documentMedia,
		const NewsExpandedLayout &layout,
		const NewsRowMetrics &metrics,
		int outerWidth,
		QRect clip) {
	return preview
		&& !layout.media.isEmpty()
		&& PaintExpandedPreview(
			p,
			preview,
			photoMedia,
			documentMedia,
			layout.media,
			layout.mediaSlot,
			metrics.thumb,
			outerWidth,
			clip,
			nullptr,
			nullptr,
			nullptr);
}

void PaintNewsSeparator(QPainter &p, int left, int height, int outerWidth) {
	p.fillRect(
		style::rtlrect(
			left,
			height - st::lineWidth,
			outerWidth - left,
			st::lineWidth,
			outerWidth),
		st::shadowFg);
}

NewsRow::NewsRow(not_null<HistoryItem*> item, Fn<void()> repaint)
: _history(item->history())
, _groupId(item->groupId())
, _items{ item }
, _repaint(std::move(repaint))
, _text(0) {
}

NewsRow::~NewsRow() = default;

not_null<History*> NewsRow::history() const {
	return _history;
}

MessageGroupId NewsRow::groupId() const {
	return _groupId;
}

const HistoryItemsList &NewsRow::items() const {
	return _items;
}

not_null<HistoryItem*> NewsRow::openItem() const {
	Expects(!_items.empty());

	return _items.front();
}

Data::MessagePosition NewsRow::position() const {
	auto result = Data::MessagePosition();
	for (const auto &item : _items) {
		result = std::max(result, item->position());
	}
	return result;
}

bool NewsRow::empty() const {
	return _items.empty();
}

LanguageId NewsRow::translatedFrom() const {
	return _prepared ? _translatedFrom : LanguageId();
}

void NewsRow::addItem(not_null<HistoryItem*> item) {
	if (ranges::contains(_items, item)) {
		return;
	}
	_items.push_back(item);
	invalidate();
}

void NewsRow::removeItem(not_null<const HistoryItem*> item) {
	const auto removed = ranges::remove(_items, item);
	if (removed == end(_items)) {
		return;
	}
	_items.erase(removed, end(_items));
	invalidate();
}

void NewsRow::invalidate() {
	ranges::sort(_items, ranges::less(), [](not_null<HistoryItem*> item) {
		return item->id;
	});
	_prepared = 0;
	_layoutWidth = 0;
	invalidateTime();
}

void NewsRow::invalidateTime() {
	_timeText = QString();
	_timeChanges = 0;
}

void NewsRow::revokeRestricted(not_null<const HistoryItem*> refreshed) {
	if (!_prepared) {
		return;
	}
	if (!_preview.spoiler && (refreshed->fullId() == _preview.origin)) {
		if (refreshed->isMediaSensitive()) {
			_preview.spoiler = true;
		} else if (_expanded) {
			const auto owner = ranges::find(_items, refreshed);
			_preview.spoiler = (owner != end(_items))
				&& (FindNewsPreviewMedia({ *owner }) != _preview);
		}
	}
	const auto revoked = [&](not_null<HistoryItem*> item) {
		return !ranges::contains(_restricted, item)
			&& !ItemUnavailableReason(item).isEmpty();
	};
	if (!ranges::any_of(_items, revoked)) {
		return;
	}
	_prepared = 0;
	_preview = NewsPreviewMedia();
	unloadHeavyPart();
	_text.clear();
	_translationText = QString();
	_translationWidth = 0;
	_lines = 0;
	_overflow = 0;
	_textHeight = 0;
	_mediaHeight = 0;
}

int NewsRow::resizeGetHeight(
		int width,
		bool expanded,
		NewsTranslator *translator) {
	if (_covered) {
		return _height;
	}
	const auto metrics = CountNewsRowMetrics();
	if ((_expanded != 0) != expanded) {
		_expanded = expanded ? 1 : 0;
		_prepared = 0;
		_ripple = nullptr;
		_spoilerThumbnail = QImage();
	}
	if (_metrics != metrics) {
		_metrics = metrics;
		_prepared = 0;
	}
	const auto natural = _prepared
		&& (_layoutWidth > 0)
		&& (_column >= _text.maxWidth());
	if (!_prepared) {
		prepare(translator);
	} else if (width > 0 && _layoutWidth == width) {
		return _height;
	}
	if (_expanded) {
		const auto layout = CountNewsExpandedLayout(
			_text,
			_metrics,
			width,
			_preview,
			!_translationText.isEmpty(),
			!_revealed,
			(natural
				? std::make_optional(NewsExpandedBody{
					.height = _textHeight,
					.cut = (_overflow != 0),
				})
				: std::nullopt));
		_column = layout.text.width();
		_layoutWidth = (_column > 0) ? width : 0;
		_lines = 0;
		_overflow = layout.more.isEmpty() ? 0 : 1;
		_textHeight = layout.text.height();
		_mediaHeight = layout.media.height();
		_height = layout.height;
		return _height;
	}
	const auto layout = CountNewsShortLayout(
		_text,
		_metrics,
		width,
		bool(_preview));
	_column = layout.column;
	_layoutWidth = (layout.column > 0) ? width : 0;
	_lines = layout.lines;
	_overflow = layout.overflow ? 1 : 0;
	_height = layout.height;
	return _height;
}

int NewsRow::height() const {
	return _height;
}

int NewsRow::top() const {
	return _top;
}

void NewsRow::setTop(int top) {
	_top = top;
}

void NewsRow::setCoverHeight(int height) {
	Expects(height >= 0);

	_covered = 1;
	_height = height;
}

void NewsRow::uncover() {
	if (_covered) {
		_covered = 0;
		_prepared = 0;
		_layoutWidth = 0;
	}
}

bool NewsRow::covered() const {
	return (_covered != 0);
}

TimeId NewsRow::timeChanges(TimeId now) const {
	validateTime(now);
	return _timeChanges;
}

void NewsRow::paint(QPainter &p, const NewsRowPaintContext &context) {
	p.fillRect(
		QRect(0, 0, context.width, _height),
		context.selected ? st::dialogsBgOver : st::dialogsBg);
	if (_ripple) {
		_ripple->paint(p, 0, 0, context.width);
		if (_ripple->empty()) {
			_ripple = nullptr;
		}
	}
	const auto &padding = st::newsRowPadding;
	const auto expanded = (_expanded != 0);
	if (context.separator) {
		PaintNewsSeparator(
			p,
			expanded ? st::defaultDialogRow.nameLeft : padding.left(),
			_height,
			context.width);
	}
	paintHeader(p, context);
	auto loading = false;
	if (expanded) {
		const auto layout = expandedLayout();
		paintUserpic(p, layout.userpic, context.width);
		if (!_translationText.isEmpty()) {
			paintTranslation(
				p,
				layout.label,
				context.selected ? st::dialogsDateFgOver : st::dialogsDateFg,
				context.width);
		}
		paintExpandedText(p, context, layout);
		loading = paintPreview(
			p,
			context,
			layout.media,
			layout.mediaSlot,
			ImageRoundRadius::Large);
	} else {
		const auto thumb = ShortThumbRect(_metrics, context.width);
		paintText(p, context);
		loading = paintPreview(
			p,
			context,
			thumb,
			thumb,
			ImageRoundRadius::Small);
	}
	validateLoading(loading || PeerUserpicLoading(_userpic));
}

bool NewsRow::revealsAt(QPoint point, int outerWidth) const {
	if (!_expanded || !_overflow) {
		return false;
	}
	const auto media = expandedLayout().media;
	return !style::rtlrect(media, outerWidth).contains(point);
}

void NewsRow::reveal() {
	_revealed = 1;
	_layoutWidth = 0;
}

void NewsRow::addRipple(
		QPoint origin,
		QSize size,
		Fn<void()> updateCallback) {
	if (_expanded) {
		return;
	} else if (!_ripple) {
		_ripple = std::make_unique<RippleAnimation>(
			st::dialogsRipple,
			RippleAnimation::RectMask(size),
			std::move(updateCallback));
	}
	_ripple->add(origin);
}

void NewsRow::stopLastRipple() {
	if (_ripple) {
		_ripple->lastStop();
	}
}

void NewsRow::unloadHeavyPart() {
	_photoMedia = nullptr;
	_documentMedia = nullptr;
	_spoiler = nullptr;
	_spoilerThumbnail = QImage();
	_cornersCache = QImage();
	_text.unloadPersistentAnimation();
	_loading.destroy();
}

void NewsRow::prepare(NewsTranslator *translator) {
	_prepared = 1;
	_restricted.clear();
	auto available = HistoryItemsList();
	auto unavailable = QString();
	for (const auto &item : _items) {
		auto reason = ItemUnavailableReason(item);
		if (reason.isEmpty()) {
			available.push_back(item);
			continue;
		}
		_restricted.push_back(item);
		if (unavailable.isEmpty()) {
			unavailable = std::move(reason);
		}
	}
	const auto expanded = (_expanded != 0);
	auto preview = FindNewsPreviewMedia(available);
	if (preview && !preview.spoiler) {
		const auto sensitive = [&](not_null<HistoryItem*> item) {
			return (item->fullId() == preview.origin)
				&& item->isMediaSensitive();
		};
		preview.spoiler = ranges::any_of(available, sensitive);
	}
	if (_preview != preview) {
		_preview = preview;
		unloadHeavyPart();
	}
	const auto computed = ComputeRowText(
		available,
		unavailable,
		bool(_preview),
		expanded,
		translator);
	const auto &text = computed.text;
	_translatedFrom = computed.from.value_or(LanguageId());
	const auto views = expanded ? openItem()->viewsCount() : -1;
	_viewsText = (views < 0)
		? QString()
		: Lang::FormatCountToShort(std::max(views, 1)).string;
	_viewsWidth = st::dialogsDateFont->width(_viewsText);
	_translationText = TranslationLabel(computed, expanded);
	_translationWidth = _translationText.isEmpty()
		? 0
		: (st::newsRowTranslateIcon.width()
			+ st::newsRowTranslateIconSkip
			+ st::dialogsDateFont->width(_translationText));
	_translating = computed.pending ? 1 : 0;
	if (expanded) {
		SetNewsExpandedText(_text, text, &_history->session(), _repaint);
		return;
	}
	const auto direction = SetNewsShortText(_text, text, _repaint);
	_textRtl = direction.rtl ? 1 : 0;
	_textMixed = direction.mixed ? 1 : 0;
}

void NewsRow::validateTime(TimeId now) const {
	if (!_timeText.isEmpty() && (!_timeChanges || now < _timeChanges)) {
		return;
	}
	_timeText = FormatNewsTime(position().date, now, &_timeChanges);
	_timeWidth = st::dialogsDateFont->width(_timeText);
}

NewsRow::Header NewsRow::countHeader(TimeId now) const {
	validateTime(now);
	if (_expanded) {
		const auto skip = st::newsRowHeaderSkip;
		const auto nameLeft = st::defaultDialogRow.nameLeft;
		const auto right = nameLeft + _column;
		const auto timeLeft = right - _timeWidth;
		const auto viewsLeft = _viewsText.isEmpty()
			? timeLeft
			: (timeLeft
				- st::historyViewsSpace
				- _viewsWidth
				- st::historyViewsWidth);
		const auto available = std::max(viewsLeft - skip - nameLeft, 0);
		const auto nameWidth = std::min(
			_history->chatListNameText().maxWidth(),
			available);
		return {
			.nameLeft = nameLeft,
			.nameWidth = nameWidth,
			.viewsLeft = viewsLeft,
			.timeLeft = timeLeft,
			.right = right,
		};
	}
	const auto label = _translationText.isEmpty()
		? 0
		: (_translationWidth + st::newsRowHeaderSkip);
	const auto header = CountNewsLabelHeader(
		_metrics,
		_column,
		_history->chatListNameText().maxWidth(),
		label + _timeWidth,
		false);
	return {
		.nameLeft = header.nameLeft,
		.nameWidth = header.nameWidth,
		.labelLeft = header.labelLeft,
		.timeLeft = header.labelLeft + label,
		.right = header.right,
	};
}

NewsExpandedLayout NewsRow::expandedLayout() const {
	return ComputeExpandedLayout(
		_metrics,
		_column,
		_textHeight,
		_mediaHeight,
		_preview.duration,
		!_translationText.isEmpty(),
		(_overflow != 0));
}

void NewsRow::paintUserpic(QPainter &p, QRect rect, int outerWidth) {
	_history->peer->paintUserpicLeft(
		p,
		_userpic,
		rect.x(),
		rect.y(),
		outerWidth,
		rect.width());
}

void NewsRow::paintHeader(QPainter &p, const NewsRowPaintContext &context) {
	const auto &padding = st::newsRowPadding;
	const auto width = context.width;
	const auto expanded = (_expanded != 0);
	const auto header = countHeader(context.unixtime);
	const auto left = expanded ? header.nameLeft : 0;
	const auto clip = expanded
		? (header.viewsLeft < left)
		: (header.timeLeft + _timeWidth > header.right);
	if (clip) {
		p.save();
		p.setClipRect(
			style::rtlrect(left, 0, header.right - left, _height, width),
			Qt::IntersectClip);
	}
	if (!expanded) {
		const auto userpic = QRect(
			padding.left(),
			padding.top() + (_metrics.header - _metrics.userpic) / 2,
			_metrics.userpic,
			_metrics.userpic);
		paintUserpic(p, userpic, width);
	}
	const auto nameHeight = st::semiboldFont->height;
	const auto nameTop = padding.top() + (_metrics.header - nameHeight) / 2;
	if (header.nameWidth > 0) {
		const auto name = style::rtlrect(
			header.nameLeft,
			nameTop,
			header.nameWidth,
			nameHeight,
			width);
		p.setPen(context.selected ? st::dialogsNameFgOver : st::dialogsNameFg);
		_history->chatListNameText().draw(p, {
			.position = name.topLeft(),
			.availableWidth = header.nameWidth,
			.elisionLines = 1,
		});
	}
	const auto time = style::rtlrect(
		header.timeLeft,
		nameTop,
		_timeWidth,
		nameHeight,
		width);
	const auto &dateFg = context.selected
		? st::dialogsDateFgOver
		: st::dialogsDateFg;
	const auto baseline = nameTop + nameHeight - st::normalFont->descent;
	p.setFont(st::dialogsDateFont);
	p.setPen(dateFg);
	if (!_viewsText.isEmpty()) {
		const auto &icon = st::historyViewsInIcon;
		const auto views = style::rtlrect(
			header.viewsLeft + st::historyViewsWidth,
			nameTop,
			_viewsWidth,
			nameHeight,
			width);
		icon.paint(
			p,
			header.viewsLeft,
			nameTop + (nameHeight - icon.height()) / 2,
			width,
			dateFg->c);
		p.drawText(views.x(), baseline, _viewsText);
	}
	p.drawText(time.x(), baseline, _timeText);
	if (!expanded && !_translationText.isEmpty()) {
		paintTranslation(
			p,
			QRect(
				header.labelLeft,
				padding.top(),
				_translationWidth,
				_metrics.header),
			_translating ? dateFg : st::windowActiveTextFg,
			width);
	}
	if (clip) {
		p.restore();
	}
}

void NewsRow::paintTranslation(
		QPainter &p,
		QRect band,
		const style::color &fg,
		int outerWidth) const {
	const auto &icon = st::newsRowTranslateIcon;
	const auto height = st::semiboldFont->height;
	const auto top = band.y() + (band.height() - height) / 2;
	const auto skip = icon.width() + st::newsRowTranslateIconSkip;
	const auto available = std::max(band.width() - skip, 0);
	const auto full = _translationWidth - skip;
	const auto fits = (full <= available);
	const auto text = fits
		? _translationText
		: st::dialogsDateFont->elided(_translationText, available);
	const auto textWidth = fits ? full : st::dialogsDateFont->width(text);
	const auto clip = (icon.width() > band.width());
	if (clip) {
		p.save();
		p.setClipRect(style::rtlrect(band, outerWidth), Qt::IntersectClip);
	}
	icon.paint(
		p,
		band.x(),
		top + (height - icon.height()) / 2,
		outerWidth,
		fg->c);
	const auto rect = style::rtlrect(
		band.x() + skip,
		top,
		textWidth,
		height,
		outerWidth);
	p.setFont(st::dialogsDateFont);
	p.setPen(fg);
	p.drawText(rect.x(), top + height - st::normalFont->descent, text);
	if (clip) {
		p.restore();
	}
}

void NewsRow::paintText(QPainter &p, const NewsRowPaintContext &context) {
	const auto layout = NewsShortLayout{
		.column = _column,
		.lines = int(_lines),
		.preview = bool(_preview),
		.overflow = (_overflow != 0),
	};
	const auto direction = NewsTextDirection{
		.rtl = (_textRtl != 0),
		.mixed = (_textMixed != 0),
	};
	PaintNewsShortText(p, _text, _metrics, layout, direction, {
		.lineCache = context.lineCache,
		.now = context.now,
		.width = context.width,
		.paused = context.paused,
	});
}

void NewsRow::paintExpandedText(
		QPainter &p,
		const NewsRowPaintContext &context,
		const NewsExpandedLayout &layout) {
	const auto &text = layout.text;
	const auto &more = layout.more;
	if (!more.isEmpty()) {
		p.save();
		p.setClipRect(
			QRect(0, 0, context.width, text.y() + text.height()),
			Qt::IntersectClip);
	}
	PaintNewsExpandedText(p, _text, text, {
		.chatStyle = context.chatStyle,
		.now = context.now,
		.clip = context.clip,
		.width = context.width,
		.colorIndex = _history->peer->colorIndex(),
		.paused = context.paused,
	});
	if (more.isEmpty()) {
		return;
	}
	p.restore();
	const auto &font = st::normalFont;
	const auto label = tr::lng_stories_show_more(tr::now);
	const auto rect = style::rtlrect(
		more.x(),
		more.y(),
		font->width(label),
		more.height(),
		context.width);
	p.setFont(font);
	p.setPen(st::windowActiveTextFg);
	p.drawText(rect.x(), rect.y() + font->ascent, label);
}

bool NewsRow::paintPreview(
		QPainter &p,
		const NewsRowPaintContext &context,
		QRect media,
		QRect badge,
		ImageRoundRadius radius) {
	if (!_preview || media.isEmpty()) {
		return false;
	}
	const auto spoiler = [&](QRect rect) {
		if (!_spoiler) {
			_spoiler = std::make_unique<SpoilerAnimation>(_repaint);
		}
		const auto paused = context.paused
			|| PowerSaving::On(PowerSaving::kChatSpoiler);
		FillSpoilerRect(
			p,
			rect,
			Images::CornersMaskRef(Images::CornersMask(radius)),
			DefaultImageSpoiler().frame(_spoiler->index(context.now, paused)),
			_cornersCache);
	};
	if (_expanded) {
		const auto side = _metrics.thumb;
		return PaintExpandedPreview(
			p,
			_preview,
			_photoMedia,
			_documentMedia,
			media,
			badge,
			side,
			context.width,
			context.clip,
			_history->peer,
			[&](not_null<Image*> image, QSize size) -> const QImage& {
				validateSpoilerThumbnail(image, ReducedSize(size, side));
				return _spoilerThumbnail;
			},
			std::cref(spoiler));
	}
	ValidatePreviewMedia(_preview, _photoMedia, _documentMedia);
	const auto rect = style::rtlrect(media, context.width);
	const auto size = rect.size();
	const auto thumbnail = PreviewThumbnail(
		_photoMedia.get(),
		_documentMedia.get(),
		false);
	const auto round = (radius == ImageRoundRadius::Large)
		? st::roundRadiusLarge
		: st::roundRadiusSmall;
	PaintThumbBackground(p, rect, round);
	if (const auto image = thumbnail.image) {
		if (_preview.spoiler) {
			validateSpoilerThumbnail(image, size);
			p.drawImage(rect.topLeft(), _spoilerThumbnail);
		} else {
			auto args = Images::PrepareArgs{
				.options = Images::RoundOptions(radius),
				.outer = size,
			};
			if (thumbnail.blurred) {
				args = args.blurred();
			}
			p.drawPixmap(
				rect.topLeft(),
				image->pixSingle(CoverSize(image->size(), size), args));
		}
	}
	if (_preview.spoiler) {
		spoiler(rect);
	}
	if (_preview.duration) {
		paintDuration(p, badge, context.width);
	}
	return thumbnail.loading;
}

void NewsRow::paintDuration(QPainter &p, QRect thumb, int outerWidth) const {
	PaintDuration(p, thumb, outerWidth, _preview.document, (_expanded != 0));
}

void NewsRow::validateSpoilerThumbnail(
		not_null<const Image*> image,
		QSize size) {
	const auto key = image->original().cacheKey();
	const auto ratio = style::DevicePixelRatio();
	if (_spoilerThumbnailKey == key
		&& _spoilerThumbnail.size() == size * ratio
		&& _spoilerThumbnail.devicePixelRatio() == ratio) {
		return;
	}
	_spoilerThumbnail = PrepareSpoilerThumbnail(image, size, (_expanded != 0));
	_spoilerThumbnailKey = key;
}

void NewsRow::validateLoading(bool loading) {
	if (!loading) {
		_loading.destroy();
	} else if (!_loading) {
		_history->session().downloaderTaskFinished(
		) | rpl::on_next([=] {
			_repaint();
		}, _loading);
	}
}

} // namespace Dialogs::Ui
