/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "dialogs/ui/dialogs_news_row.h"

#include "base/unixtime.h"
#include "data/stickers/data_custom_emoji.h"
#include "data/data_document.h"
#include "data/data_document_media.h"
#include "data/data_file_origin.h"
#include "data/data_media_types.h"
#include "data/data_peer.h"
#include "data/data_photo.h"
#include "data/data_photo_media.h"
#include "history/view/history_view_item_preview.h"
#include "history/history.h"
#include "history/history_item.h"
#include "iv/iv_rich_page.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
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
#include "styles/style_dialogs.h"

namespace Dialogs::Ui {
namespace {

constexpr auto kMaxLines = 3;
constexpr auto kMaxLinesWithPreview = 2;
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

[[nodiscard]] TextWithEntities ComputeRowText(
		const HistoryItemsList &items,
		const QString &unavailable,
		bool preview) {
	for (const auto &item : items) {
		auto text = NewsPreviewText(item->originalText());
		if (!text.empty()) {
			return text;
		}
	}
	if (!unavailable.isEmpty()) {
		return NewsPreviewText(tr::marked(unavailable));
	} else if (preview || items.empty()) {
		return {};
	} else if (items.size() > 1) {
		return AlbumDescription(items);
	}
	return NewsPreviewText(items.front()->toPreview({
		.hideSender = true,
		.generateImages = false,
		.ignoreGroup = true,
	}).text);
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

[[nodiscard]] Thumbnail PhotoThumbnail(not_null<Data::PhotoMedia*> media) {
	using Size = Data::PhotoSize;
	for (const auto size : { Size::Thumbnail, Size::Large }) {
		if (const auto image = media->image(size)) {
			return { .image = image };
		}
	}
	const auto requested = PhotoRequestSize(media->owner());
	const auto small = media->image(Size::Small);
	return {
		.image = small ? small : media->thumbnailInline(),
		.blurred = true,
		.loading = requested && !media->image(*requested),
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

[[nodiscard]] QSize CoverSize(QSize size, int side) {
	if (size.isEmpty()) {
		return { side, side };
	}
	const auto scale = std::max(
		side / float64(size.width()),
		side / float64(size.height()));
	return {
		std::max(int(std::round(size.width() * scale)), side),
		std::max(int(std::round(size.height() * scale)), side),
	};
}

[[nodiscard]] QImage PrepareSpoilerThumbnail(
		not_null<const Image*> image,
		int side) {
	const auto ratio = style::DevicePixelRatio();
	const auto chatsListRadius = st::newsRowSpoilerBlurBaseRadius * ratio;
	auto result = Images::Prepare(
		image->original(),
		CoverSize(image->size(), side) * ratio,
		{
			.options = Images::Option::TransparentBackground,
			.outer = { side, side },
		});
	result = Images::BlurLargeImage(
		std::move(result),
		chatsListRadius * side / st::dialogsMiniPreview);
	result = Images::Round(std::move(result), ImageRoundRadius::Small);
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

} // namespace

TextWithEntities NewsPreviewText(TextWithEntities text) {
	auto result = Text::Filtered(
		RemoveInternalEmoji(std::move(text)),
		{ EntityType::Spoiler, EntityType::StrikeOut });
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
	_fullHeight = -1;
	invalidateTime();
}

void NewsRow::invalidateTime() {
	_timeText = QString();
	_timeChanges = 0;
}

void NewsRow::revokeRestricted() {
	const auto revoked = [&](not_null<HistoryItem*> item) {
		return !ranges::contains(_restricted, item)
			&& !ItemUnavailableReason(item).isEmpty();
	};
	if (!_prepared || !ranges::any_of(_items, revoked)) {
		return;
	}
	_prepared = 0;
	_preview = NewsPreviewMedia();
	unloadHeavyPart();
	_text.clear();
	_lines = 0;
	_overflow = 0;
}

int NewsRow::resizeGetHeight(int width) {
	if (_covered) {
		return _height;
	}
	const auto metrics = CountMetrics();
	if (_metrics != metrics) {
		_metrics = metrics;
		_prepared = 0;
	}
	if (!_prepared) {
		prepare();
	} else if (width > 0 && _layoutWidth == width) {
		return _height;
	}
	const auto &padding = st::newsRowPadding;
	const auto preview = bool(_preview);
	const auto maxLines = preview ? kMaxLinesWithPreview : kMaxLines;
	const auto column = width
		- padding.left()
		- padding.right()
		- (preview ? (_metrics.thumb + st::newsRowThumbSkip) : 0);
	_column = std::max(column, 0);
	_layoutWidth = (column > 0) ? width : 0;
	_lines = 0;
	_overflow = 0;
	if (column > 0 && !_text.isEmpty()) {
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
		const auto counted = _text.countDimensions(geometry, request);
		_lines = std::min(int(counted.lineWidths.size()), maxLines);
		_overflow = elided ? 1 : 0;
	}
	const auto content = _lines
		? (_metrics.textTop + int(_lines) * _metrics.line)
		: _metrics.header;
	_height = padding.top()
		+ std::max(content, preview ? _metrics.thumb : 0)
		+ padding.bottom();
	return _height;
}

int NewsRow::height() const {
	return _height;
}

int NewsRow::fullHeight() const {
	return _fullHeight;
}

void NewsRow::setFullHeight(int height) {
	_fullHeight = height;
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
	if (context.separator) {
		const auto left = st::newsRowPadding.left();
		p.fillRect(
			style::rtlrect(
				left,
				_height - st::lineWidth,
				context.width - left,
				st::lineWidth,
				context.width),
			st::shadowFg);
	}
	paintHeader(p, context);
	paintText(p, context);
	const auto loading = paintPreview(p, context);
	validateLoading(loading || PeerUserpicLoading(_userpic));
}

void NewsRow::addRipple(
		QPoint origin,
		QSize size,
		Fn<void()> updateCallback) {
	if (!_ripple) {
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
	_loading.destroy();
}

NewsRow::Metrics NewsRow::CountMetrics() {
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

void NewsRow::prepare() {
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
	const auto preview = FindNewsPreviewMedia(available);
	if (_preview != preview) {
		_preview = preview;
		unloadHeavyPart();
	}
	const auto text = ComputeRowText(available, unavailable, bool(_preview));
	_text.setMarkedText(
		st::dialogsTextStyle,
		text,
		DialogTextOptions(),
		{ .repaint = _repaint });
	const auto parsed = _text.toString();
	const auto rtl = IsRtlParagraph(parsed);
	_textRtl = rtl ? 1 : 0;
	_textMixed = RunsAgainst(parsed, rtl) ? 1 : 0;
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
	const auto skip = st::newsRowHeaderSkip;
	const auto nameLeft = st::newsRowPadding.left()
		+ _metrics.userpic
		+ skip;
	const auto right = st::newsRowPadding.left() + _column;
	const auto available = std::max(
		right - nameLeft - skip - _timeWidth,
		0);
	const auto nameWidth = std::min(
		_history->chatListNameText().maxWidth(),
		available);
	return {
		.nameLeft = nameLeft,
		.nameWidth = nameWidth,
		.timeLeft = nameLeft + nameWidth + skip,
		.right = right,
	};
}

void NewsRow::paintHeader(QPainter &p, const NewsRowPaintContext &context) {
	const auto &padding = st::newsRowPadding;
	const auto width = context.width;
	const auto header = countHeader(context.unixtime);
	const auto clip = (header.timeLeft + _timeWidth > header.right);
	if (clip) {
		p.save();
		p.setClipRect(
			style::rtlrect(0, 0, header.right, _height, width),
			Qt::IntersectClip);
	}
	_history->peer->paintUserpicLeft(
		p,
		_userpic,
		padding.left(),
		padding.top() + (_metrics.header - _metrics.userpic) / 2,
		width,
		_metrics.userpic);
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
	p.setFont(st::dialogsDateFont);
	p.setPen(context.selected ? st::dialogsDateFgOver : st::dialogsDateFg);
	p.drawText(
		time.x(),
		nameTop + nameHeight - st::normalFont->descent,
		_timeText);
	if (clip) {
		p.restore();
	}
}

void NewsRow::paintText(QPainter &p, const NewsRowPaintContext &context) {
	if (!_lines) {
		return;
	}
	const auto column = _column;
	const auto rect = style::rtlrect(
		st::newsRowPadding.left(),
		st::newsRowPadding.top() + _metrics.textTop,
		column,
		int(_lines) * _metrics.line,
		context.width);
	const auto paused = context.paused
		|| PowerSaving::On(PowerSaving::kChatSpoiler);
	p.setPen(st::windowFg);
	if (!_overflow) {
		_text.draw(p, {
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
	const auto mixed = (_textMixed != 0);
	const auto extra = mixed
		? 0
		: (st::dialogsTextStyle.font->elidew + st::newsRowFadeWidth);
	const auto rtl = (_textRtl != 0);
	const auto lineHeight = _metrics.line;
	const auto last = (_preview ? kMaxLinesWithPreview : kMaxLines) - 1;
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
	_text.draw(p, paint);
	p.restore();
}

bool NewsRow::paintPreview(QPainter &p, const NewsRowPaintContext &context) {
	if (!_preview) {
		return false;
	}
	validatePreviewMedia();
	const auto side = _metrics.thumb;
	const auto thumb = QRect(
		context.width - st::newsRowPadding.right() - side,
		st::newsRowPadding.top(),
		side,
		side);
	const auto rect = style::rtlrect(thumb, context.width);
	const auto thumbnail = _photoMedia
		? PhotoThumbnail(_photoMedia.get())
		: DocumentThumbnail(_documentMedia.get());
	{
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		p.setBrush(st::newsRowThumbBg);
		p.drawRoundedRect(rect, st::roundRadiusSmall, st::roundRadiusSmall);
	}
	if (const auto image = thumbnail.image) {
		if (_preview.spoiler) {
			validateSpoilerThumbnail(image);
			p.drawImage(rect.topLeft(), _spoilerThumbnail);
		} else {
			auto args = Images::PrepareArgs{
				.options = Images::Option::RoundSmall,
				.outer = { side, side },
			};
			if (thumbnail.blurred) {
				args = args.blurred();
			}
			p.drawPixmap(
				rect.topLeft(),
				image->pixSingle(CoverSize(image->size(), side), args));
		}
	}
	if (_preview.spoiler) {
		if (!_spoiler) {
			_spoiler = std::make_unique<SpoilerAnimation>(_repaint);
		}
		const auto paused = context.paused
			|| PowerSaving::On(PowerSaving::kChatSpoiler);
		FillSpoilerRect(
			p,
			rect,
			Images::CornersMaskRef(
				Images::CornersMask(ImageRoundRadius::Small)),
			DefaultImageSpoiler().frame(_spoiler->index(context.now, paused)),
			_cornersCache);
	}
	if (_preview.duration) {
		paintDuration(p, thumb, context.width);
	}
	return thumbnail.loading;
}

void NewsRow::paintDuration(QPainter &p, QRect thumb, int outerWidth) const {
	const auto &font = st::normalFont;
	const auto padding = st::msgDateImgPadding;
	const auto text = FormatDurationText(_preview.document->duration() / 1000);
	const auto width = font->width(text) + 2 * padding.x();
	const auto height = font->height + 2 * padding.y();
	const auto badge = style::rtlrect(
		thumb.x() + thumb.width() - st::msgDateImgDelta - width,
		thumb.y() + thumb.height() - st::msgDateImgDelta - height,
		width,
		height,
		outerWidth);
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
}

void NewsRow::validateSpoilerThumbnail(not_null<const Image*> image) {
	const auto key = image->original().cacheKey();
	const auto ratio = style::DevicePixelRatio();
	const auto side = _metrics.thumb;
	if (_spoilerThumbnailKey == key
		&& _spoilerThumbnail.size() == QSize(side, side) * ratio
		&& _spoilerThumbnail.devicePixelRatio() == ratio) {
		return;
	}
	_spoilerThumbnail = PrepareSpoilerThumbnail(image, side);
	_spoilerThumbnailKey = key;
}

void NewsRow::validatePreviewMedia() {
	if (const auto photo = _preview.photo) {
		if (!_photoMedia) {
			_photoMedia = photo->createMediaView();
			if (const auto size = PhotoRequestSize(photo)) {
				_photoMedia->wanted(*size, _preview.origin);
			}
		}
	} else if (const auto document = _preview.document) {
		if (!_documentMedia) {
			_documentMedia = document->createMediaView();
			if (document->hasThumbnail()) {
				_documentMedia->thumbnailWanted(_preview.origin);
			}
		}
	}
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
