/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "overview/overview_layout.h"

#include "apiwrap.h"
#include "base/unixtime.h"
#include "boxes/sticker_set_box.h"
#include "core/application.h"
#include "core/click_handler_types.h"
#include "core/ui_integration.h" // TextContext
#include "data/data_document.h"
#include "data/data_document_media.h"
#include "data/data_document_resolver.h"
#include "data/data_file_click_handler.h"
#include "data/data_peer.h"
#include "data/data_photo_media.h"
#include "data/data_session.h"
#include "data/data_web_page.h"
// DrawThumbnailAsSongCover
#include "history/view/media/history_view_document.h"
#include "history/view/media/history_view_media_common.h"
#include "history/view/history_view_cursor_state.h"
#include "history/history.h"
#include "history/history_item.h"
#include "history/history_item_components.h"
#include "history/history_item_helpers.h"
#include "iv/iv_instance.h"
#include "lang/lang_keys.h"
#include "layout/layout_selection.h"
#include "main/main_session.h"
#include "media/audio/media_audio.h"
#include "media/player/media_player_instance.h"
#include "media/media_common.h"
#include "overview/overview_checkbox.h"
#include "overview/overview_layout_delegate.h"
#include "storage/file_upload.h"
#include "storage/localstorage.h"
#include "ui/boxes/confirm_box.h"
#include "ui/effects/round_checkbox.h"
#include "ui/effects/spoiler_mess.h"
#include "ui/image/image.h"
#include "ui/text/format_song_document_name.h"
#include "ui/text/format_values.h"
#include "ui/text/text_options.h"
#include "ui/text/text_utilities.h"
#include "ui/cached_round_corners.h"
#include "ui/painter.h"
#include "ui/power_saving.h"
#include "ui/ui_utility.h"
#include "window/window_session_controller.h"

#include "styles/style_chat.h"
#include "styles/style_chat_helpers.h"
#include "styles/style_chat_style.h"
#include "styles/style_overview.h"

namespace Overview::Layout {
namespace {

using TextState = HistoryView::TextState;

TextParseOptions _documentNameOptions = {
	TextParseMultiline | TextParseLinks | TextParseMarkdown, // flags
	0, // maxw
	0, // maxh
	Qt::LayoutDirectionAuto, // dir
};

constexpr auto kMaxInlineArea = 1280 * 720;
constexpr auto kStoryRatio = 1.46;

using ::Media::ValidFrameSize;

[[nodiscard]] bool ItemPlaying(
		not_null<DocumentData*> document,
		FullMsgId context,
		AudioMsgId::Type type) {
	const auto state = Media::Player::instance()->getState(type);
	return (state.id
			== AudioMsgId(document, context, state.id.externalPlayId()))
		&& !Media::Player::IsStoppedOrStopping(state.state);
}

[[nodiscard]] bool CanPlayInline(not_null<DocumentData*> document) {
	return ValidFrameSize(document->dimensions, kMaxInlineArea);
}

[[nodiscard]] ClickHandlerPtr MakeUrlHandler(
		const QString &url,
		EntityType type) {
	return Ui::Integration::Instance().createLinkHandler(
		EntityLinkData{
			.text = url,
			.data = url,
			.type = type,
			.shown = EntityLinkShown::Partial,
		},
		Ui::Text::MarkedContext());
}

void OpenPreferringIv(
		not_null<Window::SessionController*> controller,
		WebPageData *page,
		const TextWithEntities &text,
		const QString &url,
		QVariant context) {
	if (page && page->iv && UrlMatchesWebPage(page, url)) {
		const auto hash = ExtractHash(page, text);
		Core::App().iv().show(controller, page->iv.get(), hash);
	} else {
		Core::App().iv().openWithIvPreferred(controller, url, context);
	}
}

class IvLink final : public UrlClickHandler {
public:
	IvLink(WebPageData *page, TextWithEntities text, const QString &url)
	: UrlClickHandler(url, false)
	, _page(page)
	, _text(std::move(text)) {
	}

	void onClick(ClickContext context) const override {
		const auto button = context.button;
		if (button != Qt::LeftButton && button != Qt::MiddleButton) {
			return;
		}
		const auto my = context.other.value<ClickHandlerContext>();
		if (const auto controller = my.sessionWindow.get()) {
			OpenPreferringIv(
				controller,
				_page,
				_text,
				originalUrl(),
				context.other);
		}
	}

private:
	WebPageData *_page = nullptr;
	TextWithEntities _text;

};

[[nodiscard]] QImage CropMediaFrame(QImage image, int width, int height) {
	const auto ratio = style::DevicePixelRatio();
	width *= ratio;
	height *= ratio;
	if (image.width() == width && image.height() == height) {
		image.setDevicePixelRatio(ratio);
		return image;
	}
	// Both orders apply the same scale factor, so the visible pixels are the
	// same either way - but the intermediate they build is not. Cropping
	// first deep copies the cut region at source resolution, a few hundred
	// megabytes for a 12000x9000 photo in a square cell. Expanding to the
	// box first avoids that, but blows up the other way on an extreme aspect
	// ratio: a 2560x26 panorama expands to about 35000x360. Take whichever
	// intermediate is smaller.
	const auto wide = (image.width() * height > image.height() * width);
	const auto cropWidth = wide
		? ((image.height() * width) / height)
		: image.width();
	const auto cropHeight = wide
		? image.height()
		: ((image.width() * height) / width);
	const auto expanded = image.size().scaled(
		width,
		height,
		Qt::KeepAspectRatioByExpanding);
	const auto cropFirst = (int64(cropWidth) * cropHeight)
		< (int64(expanded.width()) * expanded.height());
	auto result = QImage();
	if (cropFirst) {
		result = image.copy(
			(image.width() - cropWidth) / 2,
			(image.height() - cropHeight) / 2,
			cropWidth,
			cropHeight
		).scaled(width, height, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
	} else {
		result = image.scaled(
			width,
			height,
			Qt::KeepAspectRatioByExpanding,
			Qt::SmoothTransformation);
		if (result.width() != width || result.height() != height) {
			result = result.copy(
				(result.width() - width) / 2,
				(result.height() - height) / 2,
				width,
				height);
		}
	}
	result.setDevicePixelRatio(ratio);
	return result;
}

void PaintSensitiveTag(QPainter &p, QRect r) {
	auto text = Ui::Text::String();
	text.setText(
		st::semiboldTextStyle,
		tr::lng_sensitive_tag(tr::now));
	const auto width = text.maxWidth();
	const auto inner = QRect(0, 0, width, text.minHeight());
	const auto outer = style::centerrect(r, inner.marginsAdded(st::paidTagPadding));
	const auto size = outer.size();
	const auto radius = std::min(size.width(), size.height()) / 2;
	auto hq = PainterHighQualityEnabler(p);

	p.setPen(Qt::NoPen);
	p.setBrush(st::radialBg);
	p.drawRoundedRect(outer, radius, radius);
	p.setPen(st::radialFg);
	text.draw(p, {
		.position = outer.marginsRemoved(st::paidTagPadding).topLeft(),
	});
}

} // namespace

ItemBase::ItemBase(
	not_null<Delegate*> delegate,
	not_null<HistoryItem*> parent)
: _delegate(delegate)
, _parent(parent)
, _dateTime(ItemDateTime(parent)) {
}

ItemBase::~ItemBase() = default;

QDateTime ItemBase::dateTime() const {
	return _dateTime;
}

void ItemBase::clickHandlerActiveChanged(
		const ClickHandlerPtr &action,
		bool active) {
	_parent->history()->session().data().requestItemRepaint(_parent);
	if (_check) {
		_check->setActive(active);
	}
}

void ItemBase::clickHandlerPressedChanged(
		const ClickHandlerPtr &action,
		bool pressed) {
	_parent->history()->session().data().requestItemRepaint(_parent);
	if (_check) {
		_check->setPressed(pressed);
	}
}

void ItemBase::invalidateCache() {
	if (_check) {
		_check->invalidateCache();
	}
}

bool ItemBase::selectionConsumesClick(QPoint) const {
	return true;
}

void ItemBase::paintCheckbox(
		QPainter &p,
		QPoint position,
		bool selected,
		const PaintContext *context) {
	if (selected || context->selecting) {
		ensureCheckboxCreated();
	}
	if (_check) {
		_check->paint(p, position, _width, selected, context->selecting);
	}
}

const style::RoundCheckbox &ItemBase::checkboxStyle() const {
	return st::overviewCheck;
}

void ItemBase::ensureCheckboxCreated() {
	if (_check) {
		return;
	}
	const auto repaint = [=] {
		_parent->history()->session().data().requestItemRepaint(_parent);
	};
	_check = std::make_unique<Checkbox>(repaint, checkboxStyle());
}

void RadialProgressItem::setDocumentLinks(
		not_null<DocumentData*> document,
		bool forceOpen) {
	const auto context = parent()->fullId();
	setLinks(
		std::make_shared<DocumentOpenClickHandler>(
			document,
			crl::guard(this, [=](FullMsgId id) {
				clearSpoiler();
				delegate()->openDocument(document, id, forceOpen);
			}),
			context),
		std::make_shared<DocumentSaveClickHandler>(document, context),
		std::make_shared<DocumentCancelClickHandler>(
			document,
			nullptr,
			context));
}

void RadialProgressItem::clickHandlerActiveChanged(
		const ClickHandlerPtr &action,
		bool active) {
	ItemBase::clickHandlerActiveChanged(action, active);
	if (action == _openl || action == _savel || action == _cancell) {
		if (iconAnimated()) {
			const auto repaint = [=] {
				parent()->history()->session().data().requestItemRepaint(
					parent());
			};
			_a_iconOver.start(
				repaint,
				active ? 0. : 1.,
				active ? 1. : 0.,
				st::msgFileOverDuration);
		}
	}
}

void RadialProgressItem::setLinks(
		ClickHandlerPtr &&openl,
		ClickHandlerPtr &&savel,
		ClickHandlerPtr &&cancell) {
	_openl = std::move(openl);
	_savel = std::move(savel);
	_cancell = std::move(cancell);
}

void RadialProgressItem::radialAnimationCallback(crl::time now) const {
	const auto updated = [&] {
		return _radial->update(dataProgress(), dataFinished(), now);
	}();
	if (!anim::Disabled() || updated) {
		parent()->history()->session().data().requestItemRepaint(parent());
	}
	if (!_radial->animating()) {
		checkRadialFinished();
	}
}

void RadialProgressItem::ensureRadial() {
	if (_radial) {
		return;
	}
	_radial = std::make_unique<Ui::RadialAnimation>([=](crl::time now) {
		radialAnimationCallback(now);
	});
}

void RadialProgressItem::checkRadialFinished() const {
	if (_radial && !_radial->animating() && dataLoaded()) {
		_radial.reset();
	}
}

RadialProgressItem::~RadialProgressItem() = default;

void StatusText::update(
		int64 newSize,
		int64 fullSize,
		TimeId duration,
		TimeId realDuration) {
	setSize(newSize);
	if (_size == Ui::FileStatusSizeReady) {
		_text = (duration >= 0) ? Ui::FormatDurationAndSizeText(duration, fullSize) : (duration < -1 ? Ui::FormatGifAndSizeText(fullSize) : Ui::FormatSizeText(fullSize));
	} else if (_size == Ui::FileStatusSizeLoaded) {
		_text = (duration >= 0) ? Ui::FormatDurationText(duration) : (duration < -1 ? u"GIF"_q : Ui::FormatSizeText(fullSize));
	} else if (_size == Ui::FileStatusSizeFailed) {
		_text = tr::lng_attach_failed(tr::now);
	} else if (_size >= 0) {
		_text = Ui::FormatDownloadText(_size, fullSize);
	} else {
		_text = Ui::FormatPlayedText(-_size - 1, realDuration);
	}
}

void StatusText::setSize(int64 newSize) {
	_size = newSize;
}

Photo::Photo(
	not_null<Delegate*> delegate,
	not_null<HistoryItem*> parent,
	not_null<PhotoData*> photo,
	MediaOptions options)
: ItemBase(delegate, parent)
, _data(photo)
, _aspectRatio(options.aspectRatio)
, _origin(std::move(options.origin))
, _spoiler((options.spoiler || parent->isMediaSensitive())
	? std::make_unique<Ui::SpoilerAnimation>([=] {
		delegate->repaintItem(this);
	})
	: nullptr)
, _sensitiveSpoiler(parent->isMediaSensitive() ? 1 : 0)
, _story(options.story)
, _storyPinned(options.storyPinned)
, _storyShowPinned(options.storyShowPinned)
, _storyHidden(options.storyHidden)
, _storyShowHidden(options.storyShowHidden)
, _link(_sensitiveSpoiler
	? HistoryView::MakeSensitiveMediaLink(
		std::make_shared<LambdaClickHandler>(crl::guard(this, [=] {
			maybeClearSensitiveSpoiler();
		})),
		parent)
	: _spoiler
	? std::make_shared<LambdaClickHandler>(crl::guard(this, [=] {
		clearSpoiler();
		_link = makeOpenPhotoHandler();
	}))
	: makeOpenPhotoHandler()) {
	if (_data->inlineThumbnailBytes().isEmpty()
		&& (_data->hasExact(Data::PhotoSize::Small)
			|| _data->hasExact(Data::PhotoSize::Thumbnail))) {
		const auto origin = _origin ? *_origin : parent->fullId();
		_data->load(Data::PhotoSize::Small, origin);
	}
}

Photo::~Photo() = default;

ClickHandlerPtr Photo::makeOpenPhotoHandler() {
	return std::make_shared<PhotoOpenClickHandler>(
		_data,
		crl::guard(this, [=](FullMsgId id) {
			clearSpoiler();
			delegate()->openPhoto(_data, id);
		}),
		parent()->fullId());
}

void Photo::initDimensions() {
	_maxw = 2 * st::overviewPhotoMinSize;
	const auto ratio = _aspectRatio
		? _aspectRatio
		: (_story ? kStoryRatio : 1.);
	_minh = int(base::SafeRound(_maxw * ratio));
}

int32 Photo::resizeGetHeight(int32 width) {
	width = _aspectRatio ? width : std::min(width, _maxw);
	if (_width != width) {
		_width = width;
		const auto ratio = _aspectRatio
			? _aspectRatio
			: (_story ? kStoryRatio : 1.);
		_height = int(base::SafeRound(_width * ratio));
	}
	return _height;
}

void Photo::paint(
		QPainter &p,
		const QRect &clip,
		TextSelection selection,
		const PaintContext *context) {
	const auto selected = (selection == FullSelection);
	const auto widthChanged = (_pix.width()
		!= (_width * style::DevicePixelRatio()));
	if (!_goodLoaded || widthChanged) {
		ensureDataMediaCreated();
		const auto good = !_spoiler
			&& (_dataMedia->loaded()
				|| _dataMedia->image(Data::PhotoSize::Thumbnail));
		if ((good && !_goodLoaded) || widthChanged) {
			if (widthChanged) {
				_goodLoaded = false;
				_goodRequested = false;
				_pix = QImage();
			}
			if (good) {
				requestGoodPix();
			}
			if (_pix.isNull()) {
				if (const auto small = _spoiler
					? nullptr
					: _dataMedia->image(Data::PhotoSize::Small)) {
					setPixFrom(small);
				} else if (const auto blurred
					= _dataMedia->thumbnailInline()) {
					setPixFrom(blurred);
				}
			}
		}
	}

	if (_pix.isNull()) {
		p.fillRect(0, 0, _width, _height, st::overviewPhotoBg);
	} else {
		p.drawImage(0, 0, _pix);
	}

	if (_spoiler) {
		const auto paused = context->paused || On(PowerSaving::kChatSpoiler);
		Ui::FillSpoilerRect(
			p,
			QRect(0, 0, _width, _height),
			Ui::DefaultImageSpoiler().frame(
				_spoiler->index(context->ms, paused)));

		if (_sensitiveSpoiler) {
			PaintSensitiveTag(p, QRect(0, 0, _width, _height));
		}
	}

	if (_storyHidden) {
		delegate()->hiddenMark()->paint(
			p,
			_pix,
			_hiddenBgCache,
			QPoint(),
			QSize(_width, _height),
			_width);
	}

	if (selected) {
		p.fillRect(0, 0, _width, _height, st::overviewPhotoSelectOverlay);
	}

	if (_storyPinned) {
		const auto &icon = selected
			? st::storyPinnedIconSelected
			: st::storyPinnedIcon;
		icon.paint(p, _width - icon.width(), 0, _width);
	}

	const auto checkDelta = st::overviewCheckSkip + st::overviewCheck.size;
	const auto checkLeft = _width - checkDelta;
	const auto checkTop = _height - checkDelta;
	paintCheckbox(p, { checkLeft, checkTop }, selected, context);
}

bool Photo::elementsAnimating() const {
	return (_spoiler != nullptr);
}

void Photo::requestGoodPix() {
	Expects(_dataMedia != nullptr);

	if (_goodRequested || !_width || !_height) {
		return;
	}
	const auto image = _dataMedia->image(Data::PhotoSize::Large)
		? _dataMedia->image(Data::PhotoSize::Large)
		: _dataMedia->image(Data::PhotoSize::Thumbnail);
	if (!image) {
		return;
	}
	_goodRequested = true;

	const auto width = _width;
	const auto height = _height;
	const auto id = ++_goodRequestId;
	const auto weak = base::make_weak(this);
	crl::async([=, original = image->original()]() mutable {
		auto result = CropMediaFrame(std::move(original), width, height);
		crl::on_main(weak, [=, result = std::move(result)]() mutable {
			weak->goodPixReady(std::move(result), id);
		});
	});
}

void Photo::goodPixReady(QImage image, uint32 id) {
	if (id != _goodRequestId) {
		return;
	}
	_goodRequested = false;
	_pix = std::move(image);
	_goodLoaded = true;
	delegate()->repaintItem(this);
}

void Photo::setPixFrom(not_null<Image*> image) {
	Expects(_width > 0 && _height > 0);

	auto img = image->original();

	// Blur allocates and detaches by the source pixel count, and 'image'
	// can be a full size photo, because image(PhotoSize::Small) falls back
	// to a larger size when no small one is available. So blur whichever of
	// the source and the result has fewer pixels: a huge photo is scaled
	// down first, while a small inline thumbnail is still blurred before it
	// is upscaled, which keeps the placeholder looking the way it did.
	const auto ratio = style::DevicePixelRatio();
	const auto blurAfterCrop = (img.width() * img.height())
		> ((_width * ratio) * (_height * ratio));
	if (!_goodLoaded && !blurAfterCrop) {
		img = Images::Blur(std::move(img));
	}
	img = CropMediaFrame(std::move(img), _width, _height);
	if (!_goodLoaded && blurAfterCrop) {
		img = Images::Blur(std::move(img));
	}
	_pix = std::move(img);

	// In case we have inline thumbnail we can unload all images and we still
	// won't get a blank image in the media viewer when the photo is opened.
	if (!_data->inlineThumbnailBytes().isEmpty()
		&& !delegate()->keepPhotoMediaLoaded()) {
		_dataMedia = nullptr;
		delegate()->unregisterHeavyItem(this);
	}
}

void Photo::ensureDataMediaCreated() const {
	if (_dataMedia) {
		return;
	}
	_dataMedia = _data->createMediaView();
	const auto origin = _origin ? *_origin : parent()->fullId();
	if (_data->inlineThumbnailBytes().isEmpty()) {
		_dataMedia->wanted(Data::PhotoSize::Small, origin);
	}
	_dataMedia->wanted(Data::PhotoSize::Thumbnail, origin);
	delegate()->registerHeavyItem(this);
}

void Photo::clearSpoiler() {
	if (_spoiler) {
		_spoiler = nullptr;
		_sensitiveSpoiler = false;
		_pix = QImage();
		delegate()->repaintItem(this);
	}
}

void Photo::maybeClearSensitiveSpoiler() {
	if (_sensitiveSpoiler) {
		clearSpoiler();
		_link = makeOpenPhotoHandler();
	}
}

void Photo::itemDataChanged() {
	const auto pinned = _storyShowPinned && parent()->isPinned();
	const auto hidden = _storyShowHidden && !parent()->storyInProfile();
	if (_storyPinned != pinned || _storyHidden != hidden) {
		_storyPinned = pinned;
		_storyHidden = hidden;
		delegate()->repaintItem(this);
	}
}

void Photo::clearHeavyPart() {
	_dataMedia = nullptr;
}

TextState Photo::getState(
		QPoint point,
		StateRequest request) const {
	if (hasPoint(point)) {
		return { parent(), _link };
	}
	return {};
}

Video::Video(
	not_null<Delegate*> delegate,
	not_null<HistoryItem*> parent,
	not_null<DocumentData*> video,
	MediaOptions options)
: RadialProgressItem(delegate, parent)
, _data(video)
, _videoCover(LookupVideoCover(video, parent))
, _aspectRatio(options.aspectRatio)
, _origin(std::move(options.origin))
, _duration(Ui::FormatDurationText(_data->duration() / 1000))
, _durationw(st::normalFont->width(_duration))
, _spoiler((options.spoiler || parent->isMediaSensitive())
	? std::make_unique<Ui::SpoilerAnimation>([=] {
		delegate->repaintItem(this);
	})
	: nullptr)
, _sensitiveSpoiler(parent->isMediaSensitive() ? 1 : 0)
, _story(options.story)
, _storyPinned(options.storyPinned)
, _storyShowPinned(options.storyShowPinned)
, _storyHidden(options.storyHidden)
, _storyShowHidden(options.storyShowHidden) {
	setDocumentLinks(_data);
	if (_sensitiveSpoiler) {
		_openl = HistoryView::MakeSensitiveMediaLink(
			std::make_shared<LambdaClickHandler>(crl::guard(this, [=] {
				clearSpoiler();
				setDocumentLinks(_data);
			})),
			parent);
	} else if (_spoiler) {
		_openl = std::make_shared<LambdaClickHandler>(crl::guard(this, [=] {
			clearSpoiler();
			setDocumentLinks(_data);
		}));
	}
	const auto origin = _origin ? *_origin : parent->fullId();
	if (!_videoCover) {
		_data->loadThumbnail(origin);
	} else if (_videoCover->inlineThumbnailBytes().isEmpty()
		&& (_videoCover->hasExact(Data::PhotoSize::Small)
			|| _videoCover->hasExact(Data::PhotoSize::Thumbnail))) {
		_videoCover->load(Data::PhotoSize::Small, origin);
	}
}

Video::~Video() = default;

void Video::initDimensions() {
	_maxw = 2 * st::overviewPhotoMinSize;
	const auto ratio = _aspectRatio
		? _aspectRatio
		: (_story ? kStoryRatio : 1.);
	_minh = int(base::SafeRound(_maxw * ratio));
}

int32 Video::resizeGetHeight(int32 width) {
	width = _aspectRatio ? width : std::min(width, _maxw);
	if (_width != width) {
		_width = width;
		const auto ratio = _aspectRatio
			? _aspectRatio
			: (_story ? kStoryRatio : 1.);
		_height = int(base::SafeRound(_width * ratio));
	}
	return _height;
}

void Video::paint(
		QPainter &p,
		const QRect &clip,
		TextSelection selection,
		const PaintContext *context) {
	ensureDataMediaCreated();

	const auto selected = (selection == FullSelection);
	const auto blurred = _videoCover
		? _videoCoverMedia->thumbnailInline()
		: _dataMedia->thumbnailInline();
	const auto thumbnail = _spoiler
		? nullptr
		: _videoCover
		? _videoCoverMedia->image(Data::PhotoSize::Small)
		: _dataMedia->thumbnail();
	const auto good = _spoiler
		? nullptr
		: _videoCover
		? _videoCoverMedia->image(Data::PhotoSize::Large)
		: _dataMedia->goodThumbnail();

	bool loaded = dataLoaded(), displayLoading = _data->displayLoading();
	if (displayLoading) {
		ensureRadial();
		if (!_radial->animating()) {
			_radial->start(dataProgress());
		}
	}
	updateStatusText();
	const auto radial = isRadialAnimation();
	const auto radialOpacity = radial ? _radial->opacity() : 0.;

	const auto widthChanged = (_pix.width()
		!= _width * style::DevicePixelRatio());
	if (widthChanged) {
		_pix = QImage();
		_pixBlurred = true;
		_goodRequested = false;
	}
	const auto better = good ? good : thumbnail;
	if (_pix.isNull()) {
		if (const auto source = blurred ? blurred : better) {
			auto img = (source == blurred)
				? Images::Blur(source->original())
				: source->original();
			_pix = CropMediaFrame(std::move(img), _width, _height);
			_pixBlurred = (source == blurred);
		}
	}
	if (better && _pixBlurred) {
		requestGoodPix(better);
	}

	if (_pix.isNull()) {
		p.fillRect(0, 0, _width, _height, st::overviewPhotoBg);
	} else {
		p.drawImage(0, 0, _pix);
	}

	if (_spoiler) {
		const auto paused = context->paused || On(PowerSaving::kChatSpoiler);
		Ui::FillSpoilerRect(
			p,
			QRect(0, 0, _width, _height),
			Ui::DefaultImageSpoiler().frame(
				_spoiler->index(context->ms, paused)));

		if (_sensitiveSpoiler) {
			PaintSensitiveTag(p, QRect(0, 0, _width, _height));
		}
	}

	if (_storyHidden) {
		delegate()->hiddenMark()->paint(
			p,
			_pix,
			_hiddenBgCache,
			QPoint(),
			QSize(_width, _height),
			_width);
	}

	if (selected) {
		p.fillRect(QRect(0, 0, _width, _height), st::overviewPhotoSelectOverlay);
	}

	if (_storyPinned) {
		const auto &icon = selected
			? st::storyPinnedIconSelected
			: st::storyPinnedIcon;
		icon.paint(p, _width - icon.width(), 0, _width);
	}

	if (!selected && !context->selecting && radialOpacity < 1.) {
		if (clip.intersects(QRect(0, _height - st::normalFont->height, _width, st::normalFont->height))) {
			const auto download = !loaded && !_dataMedia->canBePlayed();
			const auto &icon = download
				? (selected ? st::overviewVideoDownloadSelected : st::overviewVideoDownload)
				: (selected ? st::overviewVideoPlaySelected : st::overviewVideoPlay);
			const auto text = download ? _status.text() : _duration;
			const auto textw = download
				? st::normalFont->width(text)
				: _durationw;
			const auto margin = st::overviewVideoStatusMargin;
			const auto padding = st::overviewVideoStatusPadding;
			const auto statusX = margin + padding.x(), statusY = _height - margin - padding.y() - st::normalFont->height;
			const auto fullW = icon.width()
				+ 3 * padding.x()
				+ textw;
			const auto showText = (fullW <= _width - 2 * margin);
			const auto statusW = showText
				? fullW
				: (icon.width() + 2 * padding.x());
			const auto statusH = st::normalFont->height + 2 * padding.y();
			p.setOpacity(1. - radialOpacity);
			Ui::FillRoundRect(p, statusX - padding.x(), statusY - padding.y(), statusW, statusH, selected ? st::msgDateImgBgSelected : st::msgDateImgBg, selected ? Ui::OverviewVideoSelectedCorners : Ui::OverviewVideoCorners);
			p.setFont(st::normalFont);
			p.setPen(st::msgDateImgFg);
			icon.paint(p, statusX, statusY + (st::normalFont->height - icon.height()) / 2, _width);
			if (showText) {
				Ui::DrawTextLeft(
					p,
					statusX + icon.width() + padding.x(),
					statusY,
					_width,
					text,
					statusW - 2 * padding.x());
			}
		}
	}

	QRect inner((_width - st::overviewVideoRadialSize) / 2, (_height - st::overviewVideoRadialSize) / 2, st::overviewVideoRadialSize, st::overviewVideoRadialSize);
	if (radial && clip.intersects(inner)) {
		p.setOpacity(radialOpacity);
		p.setPen(Qt::NoPen);
		if (selected) {
			p.setBrush(st::msgDateImgBgSelected);
		} else {
			auto over = ClickHandler::showAsActive((_data->loading() || _data->uploading()) ? _cancell : (loaded || _dataMedia->canBePlayed()) ? _openl : _savel);
			p.setBrush(anim::brush(st::msgDateImgBg, st::msgDateImgBgOver, _a_iconOver.value(over ? 1. : 0.)));
		}

		{
			auto hq = PainterHighQualityEnabler(p);
			p.drawEllipse(inner);
		}

		const auto icon = [&] {
			return &(selected ? st::historyFileThumbCancelSelected : st::historyFileThumbCancel);
		}();
		icon->paintInCenter(p, inner);
		if (radial) {
			p.setOpacity(1);
			QRect rinner(inner.marginsRemoved(QMargins(st::msgFileRadialLine, st::msgFileRadialLine, st::msgFileRadialLine, st::msgFileRadialLine)));
			_radial->draw(p, rinner, st::msgFileRadialLine, selected ? st::historyFileThumbRadialFgSelected : st::historyFileThumbRadialFg);
		}
	}
	p.setOpacity(1);

	const auto checkDelta = st::overviewCheckSkip + st::overviewCheck.size;
	const auto checkLeft = _width - checkDelta;
	const auto checkTop = _height - checkDelta;
	paintCheckbox(p, { checkLeft, checkTop }, selected, context);
}

bool Video::elementsAnimating() const {
	return RadialProgressItem::elementsAnimating() || (_spoiler != nullptr);
}

void Video::requestGoodPix(not_null<Image*> image) {
	if (_goodRequested || !_width || !_height) {
		return;
	}
	_goodRequested = true;

	const auto width = _width;
	const auto height = _height;
	const auto id = ++_goodRequestId;
	const auto weak = base::make_weak(this);
	crl::async([=, original = image->original()]() mutable {
		auto result = CropMediaFrame(std::move(original), width, height);
		crl::on_main(weak, [=, result = std::move(result)]() mutable {
			weak->goodPixReady(std::move(result), id);
		});
	});
}

void Video::goodPixReady(QImage image, uint32 id) {
	if (id != _goodRequestId) {
		return;
	}
	_goodRequested = false;
	_pix = std::move(image);
	_pixBlurred = false;
	delegate()->repaintItem(this);
}

void Video::ensureDataMediaCreated() const {
	if (_dataMedia && (!_videoCover || _videoCoverMedia)) {
		return;
	}
	_dataMedia = _data->createMediaView();
	const auto origin = _origin ? *_origin : parent()->fullId();
	if (_videoCover) {
		_videoCoverMedia = _videoCover->createMediaView();
		_videoCover->load(Data::PhotoSize::Large, origin);
	} else {
		_dataMedia->goodThumbnailWanted();
		_dataMedia->thumbnailWanted(origin);
	}
	delegate()->registerHeavyItem(this);
}

void Video::clearSpoiler() {
	if (_spoiler) {
		_spoiler = nullptr;
		_sensitiveSpoiler = false;
		_pix = QImage();
		delegate()->repaintItem(this);
	}
}

void Video::maybeClearSensitiveSpoiler() {
	if (_sensitiveSpoiler) {
		clearSpoiler();
		setDocumentLinks(_data);
	}
}

void Video::itemDataChanged() {
	const auto pinned = _storyShowPinned && parent()->isPinned();
	const auto hidden = _storyShowHidden && !parent()->storyInProfile();
	if (_storyPinned != pinned || _storyHidden != hidden) {
		_storyPinned = pinned;
		_storyHidden = hidden;
		delegate()->repaintItem(this);
	}
}

void Video::clearHeavyPart() {
	_dataMedia = nullptr;
	_videoCoverMedia = nullptr;
}

float64 Video::dataProgress() const {
	ensureDataMediaCreated();
	return _dataMedia->progress();
}

bool Video::dataFinished() const {
	return !_data->loading();
}

bool Video::dataLoaded() const {
	ensureDataMediaCreated();
	return _dataMedia->loaded();
}

bool Video::iconAnimated() const {
	return true;
}

TextState Video::getState(
		QPoint point,
		StateRequest request) const {
	if (hasPoint(point)) {
		ensureDataMediaCreated();
		const auto link = (_sensitiveSpoiler || _origin)
			? _openl
			: (_data->loading() || _data->uploading())
			? _cancell
			: (dataLoaded() || _dataMedia->canBePlayed())
			? _openl
			: _savel;
		return { parent(), link };
	}
	return {};
}

void Video::updateStatusText() {
	auto statusSize = int64();
	if (_data->status == FileDownloadFailed || _data->status == FileUploadFailed) {
		statusSize = Ui::FileStatusSizeFailed;
	} else if (_data->uploading()) {
		statusSize = _data->uploadingData->offset;
	} else if (dataLoaded()) {
		statusSize = Ui::FileStatusSizeLoaded;
	} else {
		statusSize = Ui::FileStatusSizeReady;
	}
	if (statusSize != _status.size()) {
		auto status = statusSize;
		auto size = _data->size;
		if (statusSize >= 0 && statusSize < 0xFF000000LL) {
			size = status;
			status = Ui::FileStatusSizeReady;
		}
		_status.update(status, size, -1, 0);
		_status.setSize(statusSize);
	}
}

Voice::Voice(
	not_null<Delegate*> delegate,
	not_null<HistoryItem*> parent,
	not_null<DocumentData*> voice,
	const style::OverviewFileLayout &st,
	bool globalSearch)
: RadialProgressItem(delegate, parent)
, _data(voice)
, _namel(std::make_shared<DocumentOpenClickHandler>(
	_data,
	crl::guard(this, [=](FullMsgId id) {
		delegate->openDocument(_data, id);
	}),
	parent->fullId()))
, _st(st)
, _globalSearch(globalSearch) {
	AddComponents(Info::Bit());

	setDocumentLinks(_data);
	_data->loadThumbnail(parent->fullId());

	updateName();
	if (_globalSearch) {
		watchSearchName();
	}
	const auto dateText = tr::link(
		langDateTime(base::unixtime::parse(parent->date()))); // Link 1.
	_details.setMarkedText(
		st::defaultTextStyle,
		tr::lng_date_and_duration(
			tr::now,
			lt_date,
			dateText,
			lt_duration,
			{ .text = Ui::FormatDurationText(_data->duration() / 1000) },
			tr::marked));
	_details.setLink(1, JumpToMessageClickHandler(parent));
}

void Voice::initDimensions() {
	_maxw = _st.maxWidth;
	_minh = _st.songPadding.top() + _st.songThumbSize + _st.songPadding.bottom() + st::lineWidth;
}

void Voice::paint(
		QPainter &p,
		const QRect &clip,
		TextSelection selection,
		const PaintContext *context) {
	ensureDataMediaCreated();
	bool selected = (selection == FullSelection);
	bool loaded = dataLoaded(), displayLoading = _data->displayLoading();

	if (displayLoading) {
		ensureRadial();
		if (!_radial->animating()) {
			_radial->start(dataProgress());
		}
	}
	const auto showPause = updateStatusText();
	if (!_globalSearch
		&& _nameVersion < parent()->fromOriginal()->nameVersion()) {
		updateName();
	}
	const auto radial = isRadialAnimation();

	const auto nameleft = _st.songPadding.left()
		+ _st.songThumbSize
		+ _st.songPadding.right();
	const auto nameright = _st.songPadding.left();
	const auto nametop = _st.songNameTop;
	const auto statustop = _st.songStatusTop;
	const auto namewidth = _width - nameleft - nameright;

	const auto inner = style::rtlrect(
		_st.songPadding.left(),
		_st.songPadding.top(),
		_st.songThumbSize,
		_st.songThumbSize,
		_width);
	if (clip.intersects(inner)) {
		if (_data->hasThumbnail()) {
			ensureDataMediaCreated();
		}
		const auto thumbnail = _dataMedia
			? _dataMedia->thumbnail()
			: nullptr;
		const auto blurred = _dataMedia
			? _dataMedia->thumbnailInline()
			: nullptr;

		p.setPen(Qt::NoPen);
		if (thumbnail || blurred) {
			const auto options = Images::Option::RoundCircle
				| (blurred ? Images::Option::Blur : Images::Option());
			const auto thumb = (thumbnail ? thumbnail : blurred)->pix(
				inner.size(),
				{ .options = options });
			p.drawPixmap(inner.topLeft(), thumb);
		} else if (_data->hasThumbnail()) {
			auto hq = PainterHighQualityEnabler(p);
			p.setBrush(st::imageBg);
			p.drawEllipse(inner);
		}
		const auto &checkLink = (_data->loading() || _data->uploading())
			? _cancell
			: (_dataMedia->canBePlayed() || loaded)
			? _openl
			: _savel;
		if (selected) {
			p.setBrush((thumbnail || blurred) ? st::msgDateImgBgSelected : st::msgFileInBgSelected);
		} else if (_data->hasThumbnail()) {
			auto over = ClickHandler::showAsActive(checkLink);
			p.setBrush(anim::brush(st::msgDateImgBg, st::msgDateImgBgOver, _a_iconOver.value(over ? 1. : 0.)));
		} else {
			auto over = ClickHandler::showAsActive(checkLink);
			p.setBrush(anim::brush(st::msgFileInBg, st::msgFileInBgOver, _a_iconOver.value(over ? 1. : 0.)));
		}
		{
			auto hq = PainterHighQualityEnabler(p);
			p.drawEllipse(inner);
		}

		if (radial) {
			QRect rinner(inner.marginsRemoved(QMargins(st::msgFileRadialLine, st::msgFileRadialLine, st::msgFileRadialLine, st::msgFileRadialLine)));
			const auto &bg = selected ? st::historyFileInRadialFgSelected : st::historyFileInRadialFg;
			_radial->draw(p, rinner, st::msgFileRadialLine, bg);
		}

		const auto icon = [&] {
			if (_data->loading() || _data->uploading()) {
				return &(selected ? _st.voiceCancelSelected : _st.voiceCancel);
			} else if (showPause) {
				return &(selected ? _st.voicePauseSelected : _st.voicePause);
			} else if (_dataMedia->canBePlayed()) {
				return &(selected ? _st.voicePlaySelected : _st.voicePlay);
			}
			return &(selected
				? _st.voiceDownloadSelected
				: _st.voiceDownload);
		}();
		icon->paintInCenter(p, inner);
	}

	const auto nameRect = style::rtlrect(
		nameleft,
		nametop,
		namewidth,
		st::semiboldFont->height,
		_width);
	if (clip.intersects(nameRect)) {
		p.setPen(st::historyFileNameInFg);
		_name.draw(
			p,
			Ui::Text::PaintContext{
				.position = nameRect.topLeft(),
				.availableWidth = namewidth,
				.paused = context && context->paused,
				.pausedEmoji = On(PowerSaving::kEmojiChat),
				.elisionLines = 1,
			});
	}

	const auto statusRect = style::rtlrect(
		nameleft,
		statustop,
		namewidth,
		st::normalFont->height,
		_width);
	if (clip.intersects(statusRect)) {
		p.setFont(st::normalFont);
		p.setPen(selected ? st::mediaInFgSelected : st::mediaInFg);
		int32 unreadx = nameleft;
		if (_status.size() == Ui::FileStatusSizeLoaded || _status.size() == Ui::FileStatusSizeReady) {
			_details.draw(
				p,
				{
					.position = statusRect.topLeft(),
					.availableWidth = namewidth,
					.palette = selected
						? &st::mediaInPaletteSelected
						: &st::mediaInPalette,
					.elisionLines = 1,
				});
			unreadx += _details.maxWidth();
		} else {
			int32 statusw = st::normalFont->width(_status.text());
			Ui::DrawTextLeft(
				p,
				nameleft,
				statustop,
				_width,
				_status.text(),
				statusw);
			unreadx += statusw;
		}
		auto captionLeft = unreadx + st::mediaUnreadSkip;
		if (parent()->hasUnreadMediaFlag() && unreadx + st::mediaUnreadSkip + st::mediaUnreadSize <= _width) {
			p.setPen(Qt::NoPen);
			p.setBrush(selected ? st::msgFileInBgSelected : st::msgFileInBg);

			{
				auto hq = PainterHighQualityEnabler(p);
				p.drawEllipse(style::rtlrect(unreadx + st::mediaUnreadSkip, statustop + st::mediaUnreadTop, st::mediaUnreadSize, st::mediaUnreadSize, _width));
			}
			captionLeft += st::mediaUnreadSkip + st::mediaUnreadSize;
		}
		if (!_caption.isEmpty()) {
			p.setPen(st::historyFileNameInFg);
			const auto w = _width - captionLeft - st::defaultScrollArea.width;
			_caption.draw(p, Ui::Text::PaintContext{
				.position = QPoint(captionLeft, statustop),
				.availableWidth = w,
				.spoiler = Ui::Text::DefaultSpoilerCache(),
				.paused = context
					? context->paused
					: On(PowerSaving::kEmojiChat),
				.pausedEmoji = On(PowerSaving::kEmojiChat),
				.pausedSpoiler = On(PowerSaving::kChatSpoiler),
				.elisionLines = 1,
			});
		}
	}

	const auto checkDelta = _st.songThumbSize
		+ st::overviewCheckSkip
		- st::overviewSmallCheck.size;
	const auto checkLeft = _st.songPadding.left() + checkDelta;
	const auto checkTop = _st.songPadding.top() + checkDelta;
	paintCheckbox(p, { checkLeft, checkTop }, selected, context);
}

bool Voice::elementsAnimating() const {
	return RadialProgressItem::elementsAnimating()
		|| _details.hasPersistentAnimation()
		|| _caption.hasPersistentAnimation()
		|| ItemPlaying(_data, parent()->fullId(), AudioMsgId::Type::Voice);
}

TextState Voice::getState(
		QPoint point,
		StateRequest request) const {
	ensureDataMediaCreated();
	const auto loaded = dataLoaded();

	const auto nameleft = _st.songPadding.left()
		+ _st.songThumbSize
		+ _st.songPadding.right();
	const auto nameright = _st.songPadding.left();
	const auto nametop = _st.songNameTop;
	const auto statustop = _st.songStatusTop;

	const auto inner = style::rtlrect(
		_st.songPadding.left(),
		_st.songPadding.top(),
		_st.songThumbSize,
		_st.songThumbSize,
		_width);
	if (inner.contains(point)) {
		const auto link = (_data->loading() || _data->uploading())
			? _cancell
			: (_dataMedia->canBePlayed() || loaded)
			? _openl
			: _savel;
		return { parent(), link };
	}
	auto result = TextState(parent());
	const auto statusmaxwidth = _width - nameleft - nameright;
	const auto statusrect = style::rtlrect(
		nameleft,
		statustop,
		statusmaxwidth,
		st::normalFont->height,
		_width);
	if (statusrect.contains(point)) {
		if (_status.size() == Ui::FileStatusSizeLoaded || _status.size() == Ui::FileStatusSizeReady) {
			auto textState = _details.getStateLeft(point - QPoint(nameleft, statustop), _width, _width);
			result.link = textState.link;
			result.cursor = textState.uponSymbol
				? HistoryView::CursorState::Text
				: HistoryView::CursorState::None;
		}
	}
	const auto namewidth = std::min(
		_width - nameleft - nameright,
		_name.maxWidth());
	const auto namerect = style::rtlrect(
		nameleft,
		nametop,
		namewidth,
		st::normalFont->height,
		_width);
	if (namerect.contains(point) && !result.link && !_data->loading()) {
		return { parent(), _namel };
	}
	return result;
}

void Voice::ensureDataMediaCreated() const {
	if (_dataMedia) {
		return;
	}
	_dataMedia = _data->createMediaView();
	delegate()->registerHeavyItem(this);
}

void Voice::clearHeavyPart() {
	_dataMedia = nullptr;
}

float64 Voice::dataProgress() const {
	ensureDataMediaCreated();
	return _dataMedia->progress();
}

bool Voice::dataFinished() const {
	return !_data->loading();
}

bool Voice::dataLoaded() const {
	ensureDataMediaCreated();
	return _dataMedia->loaded();
}

bool Voice::iconAnimated() const {
	return true;
}

const style::RoundCheckbox &Voice::checkboxStyle() const {
	return st::overviewSmallCheck;
}

void Voice::updateName() {
	if (_globalSearch) {
		updateSearchName();
	} else if (parent()->Has<HistoryMessageForwarded>()) {
		const auto info = parent()->originalHiddenSenderInfo();
		const auto name = info
			? tr::lng_forwarded(tr::now, lt_user, info->nameText().toString())
			: parent()->fromOriginal()->isChannel()
			? tr::lng_forwarded_channel(
				tr::now,
				lt_channel,
				parent()->fromOriginal()->name())
			: tr::lng_forwarded(
				tr::now,
				lt_user,
				parent()->fromOriginal()->name());
		_name.setText(st::semiboldTextStyle, name, Ui::NameTextOptions());
	} else {
		_name.setText(
			st::semiboldTextStyle,
			parent()->from()->name(),
			Ui::NameTextOptions());
	}
	_nameVersion = parent()->fromOriginal()->nameVersion();
	_caption.setMarkedText(
		st::defaultTextStyle,
		parent()->originalText(),
		Ui::DialogTextOptions(),
		Core::TextContext({
			.session = &parent()->history()->session(),
			.repaint = [=] { delegate()->repaintItem(this); },
		}));
}

bool Voice::updateStatusText() {
	auto showPause = false;
	auto statusSize = int64();
	auto realDuration = TimeId();
	if (_data->status == FileDownloadFailed || _data->status == FileUploadFailed) {
		statusSize = Ui::FileStatusSizeFailed;
	} else if (dataLoaded()) {
		statusSize = Ui::FileStatusSizeLoaded;
	} else {
		statusSize = Ui::FileStatusSizeReady;
	}

	const auto state = Media::Player::instance()->getState(AudioMsgId::Type::Voice);
	if (state.id == AudioMsgId(_data, parent()->fullId(), state.id.externalPlayId())
		&& !Media::Player::IsStoppedOrStopping(state.state)) {
		statusSize = -1 - (state.position / state.frequency);
		realDuration = (state.length / state.frequency);
		showPause = Media::Player::ShowPauseIcon(state.state);
	}

	if (statusSize != _status.size()) {
		_status.update(statusSize, _data->size, _data->duration() / 1000, realDuration);
	}
	return showPause;
}

Document::Document(
	not_null<Delegate*> delegate,
	not_null<HistoryItem*> parent,
	DocumentFields fields,
	const style::OverviewFileLayout &st)
: RadialProgressItem(delegate, parent)
, _data(fields.document)
, _msgl(parent->isHistoryEntry()
	? JumpToMessageClickHandler(parent)
	: nullptr)
, _namel(std::make_shared<DocumentOpenClickHandler>(
	_data,
	crl::guard(this, [=](FullMsgId id) {
		delegate->openDocument(_data, id);
	}),
	parent->fullId()))
, _st(st)
, _generic(::Layout::DocumentGenericPreview::Create(_data))
, _externalLoading(std::move(fields.externalLoading))
, _forceFileLayout(fields.forceFileLayout)
, _date(langDateTime(base::unixtime::parse(fields.dateOverride
	? fields.dateOverride
	: parent->date())))
, _ext(_generic.ext)
, _datew(st::normalFont->width(_date)) {
	_name.setMarkedText(
		st::defaultTextStyle,
		(!_forceFileLayout
			? Ui::Text::FormatSongNameFor(_data).textWithEntities()
			: Ui::Text::FormatDownloadsName(_data)),
		_documentNameOptions);

	AddComponents(Info::Bit());

	setDocumentLinks(_data);
	if (auto cancel = std::move(fields.externalCancel)) {
		_cancell = std::make_shared<LambdaClickHandler>(crl::guard(
			this,
			[cancel = std::move(cancel)] { cancel(); }));
	}

	_status.update(
		Ui::FileStatusSizeReady,
		_data->size,
		songLayout() ? (_data->duration() / 1000) : -1,
		0);

	if (withThumb()) {
		if (_data->hasThumbnail()) {
			_data->loadThumbnail(parent->fullId());
			auto tw = style::ConvertScale(
				_data->thumbnailLocation().width());
			auto th = style::ConvertScale(
				_data->thumbnailLocation().height());
			if (tw > th) {
				_thumbw = (tw * _st.fileThumbSize) / th;
			} else {
				_thumbw = _st.fileThumbSize;
			}
		} else {
			_thumbw = _st.fileThumbSize;
		}
	} else {
		_thumbw = 0;
	}

	_extw = st::overviewFileExtFont->width(_ext);
	if (_extw > _st.fileThumbSize - st::overviewFileExtPadding * 2) {
		_ext = st::overviewFileExtFont->elided(_ext, _st.fileThumbSize - st::overviewFileExtPadding * 2, Qt::ElideMiddle);
		_extw = st::overviewFileExtFont->width(_ext);
	}
}

bool Document::downloadInCorner() const {
	return _data->isAudioFile()
		&& parent()->allowsMediaDownloadControls()
		&& _data->canBeStreamed()
		&& !_data->inappPlaybackFailed();
}

void Document::initDimensions() {
	_maxw = _st.maxWidth;
	if (songLayout()) {
		_minh = _st.songPadding.top() + _st.songThumbSize + _st.songPadding.bottom();
	} else {
		_minh = _st.filePadding.top() + _st.fileThumbSize + _st.filePadding.bottom() + st::lineWidth;
	}
}

void Document::paint(
		QPainter &p,
		const QRect &clip,
		TextSelection selection,
		const PaintContext *context) {
	ensureDataMediaCreated();

	const auto selected = (selection == FullSelection);

	const auto cornerDownload = downloadInCorner();

	_dataMedia->automaticLoad(parent()->fullId(), parent());
	const auto loaded = dataLoaded();
	const auto displayLoading = externalLoading().has_value()
		|| _data->displayLoading();

	if (displayLoading) {
		ensureRadial();
		if (!_radial->animating()) {
			_radial->start(dataProgress());
		}
	}
	const auto showPause = updateStatusText();
	const auto radial = isRadialAnimation();

	int32 nameleft = 0, nametop = 0, nameright = 0, statustop = 0, datetop = -1;
	const auto wthumb = withThumb();

	const auto isSong = songLayout();
	if (isSong) {
		nameleft = _st.songPadding.left() + _st.songThumbSize + _st.songPadding.right();
		nameright = _st.songPadding.left();
		nametop = _st.songNameTop;
		statustop = _st.songStatusTop;

		auto inner = style::rtlrect(_st.songPadding.left(), _st.songPadding.top(), _st.songThumbSize, _st.songThumbSize, _width);
		if (clip.intersects(inner)) {
			const auto isLoading = (!cornerDownload
				&& (_data->loading() || _data->uploading()));
			p.setPen(Qt::NoPen);

			using namespace HistoryView;
			const auto coverDrawn = _data->isSongWithCover()
				&& DrawThumbnailAsSongCover(
					p,
					st::songCoverOverlayFg,
					_dataMedia,
					inner,
					selected
						? &st::defaultTextPalette.selectOverlay
						: nullptr);
			if (!coverDrawn) {
				if (selected) {
					p.setBrush(st::msgFileInBgSelected);
				} else {
					const auto over = ClickHandler::showAsActive(isLoading
						? _cancell
						: (loaded || _dataMedia->canBePlayed())
						? _openl
						: _savel);
					p.setBrush(anim::brush(
						_st.songIconBg,
						_st.songOverBg,
						_a_iconOver.value(over ? 1. : 0.)));
				}
				auto hq = PainterHighQualityEnabler(p);
				p.drawEllipse(inner);
			}

			const auto icon = [&] {
				if (!coverDrawn) {
					if (isLoading) {
						return &(selected
							? _st.voiceCancelSelected
							: _st.voiceCancel);
					} else if (showPause) {
						return &(selected
							? _st.voicePauseSelected
							: _st.voicePause);
					} else if (loaded || _dataMedia->canBePlayed()) {
						return &(selected
							? _st.voicePlaySelected
							: _st.voicePlay);
					}
					return &(selected
						? _st.voiceDownloadSelected
						: _st.voiceDownload);
				}
				if (isLoading) {
					return &(selected ? _st.songCancelSelected : _st.songCancel);
				} else if (showPause) {
					return &(selected ? _st.songPauseSelected : _st.songPause);
				} else if (loaded || _dataMedia->canBePlayed()) {
					return &(selected ? _st.songPlaySelected : _st.songPlay);
				}
				return &(selected ? _st.songDownloadSelected : _st.songDownload);
			}();
			icon->paintInCenter(p, inner);

			if (radial && !cornerDownload) {
				auto rinner = inner.marginsRemoved(QMargins(st::msgFileRadialLine, st::msgFileRadialLine, st::msgFileRadialLine, st::msgFileRadialLine));
				const auto &bg = selected ? st::historyFileInRadialFgSelected : st::historyFileInRadialFg;
				_radial->draw(p, rinner, st::msgFileRadialLine, bg);
			}

			drawCornerDownload(p, selected, context);
		}
	} else {
		nameleft = _st.fileThumbSize + _st.filePadding.right();
		nametop = st::linksBorder + _st.fileNameTop;
		statustop = st::linksBorder + _st.fileStatusTop;
		datetop = st::linksBorder + _st.fileDateTop;

		QRect border(style::rtlrect(nameleft, 0, _width - nameleft, st::linksBorder, _width));
		if (!context->skipBorder && clip.intersects(border)) {
			p.fillRect(clip.intersected(border), st::linksBorderFg);
		}

		QRect rthumb(style::rtlrect(0, st::linksBorder + _st.filePadding.top(), _st.fileThumbSize, _st.fileThumbSize, _width));
		if (clip.intersects(rthumb)) {
			paintThumbnail(p, rthumb, wthumb, !radial && loaded);
			if (selected) {
				p.setPen(Qt::NoPen);
				p.setBrush(st::defaultTextPalette.selectOverlay);
				p.drawRoundedRect(
					rthumb,
					st::roundRadiusSmall,
					st::roundRadiusSmall);
			}

			if (radial || (!loaded && !activeLoading())) {
				QRect inner(rthumb.x() + (rthumb.width() - _st.songThumbSize) / 2, rthumb.y() + (rthumb.height() - _st.songThumbSize) / 2, _st.songThumbSize, _st.songThumbSize);
				if (clip.intersects(inner)) {
					auto radialOpacity = (radial && loaded && !_data->uploading()) ? _radial->opacity() : 1;
					p.setPen(Qt::NoPen);
					if (selected) {
						p.setBrush(wthumb
							? st::msgDateImgBgSelected
							: _generic.selected);
					} else {
						auto over = ClickHandler::showAsActive(activeLoading()
							? _cancell
							: _savel);
						p.setBrush(anim::brush(
							wthumb ? st::msgDateImgBg : _generic.dark,
							wthumb ? st::msgDateImgBgOver : _generic.over,
							_a_iconOver.value(over ? 1. : 0.)));
					}
					p.setOpacity(radialOpacity * p.opacity());

					{
						auto hq = PainterHighQualityEnabler(p);
						p.drawEllipse(inner);
					}

					p.setOpacity(radialOpacity);
					auto icon = ([loaded, this, selected] {
						if (loaded || activeLoading()) {
							return &(selected ? st::historyFileThumbCancelSelected : st::historyFileThumbCancel);
						}
						return &(selected ? st::historyFileThumbDownloadSelected : st::historyFileThumbDownload);
					})();
					icon->paintInCenter(p, inner);
					if (radial) {
						p.setOpacity(1);

						QRect rinner(inner.marginsRemoved(QMargins(st::msgFileRadialLine, st::msgFileRadialLine, st::msgFileRadialLine, st::msgFileRadialLine)));
						_radial->draw(p, rinner, st::msgFileRadialLine, selected ? st::historyFileThumbRadialFgSelected : st::historyFileThumbRadialFg);
					}
				}
			}
		}
	}

	const auto availwidth = _width - nameleft - nameright;
	const auto namewidth = std::min(availwidth, _name.maxWidth());
	if (clip.intersects(style::rtlrect(nameleft, nametop, namewidth, st::semiboldFont->height, _width))) {
		p.setPen(st::historyFileNameInFg);
		_name.drawLeftElided(p, nameleft, nametop, namewidth, _width);
	}

	if (clip.intersects(style::rtlrect(nameleft, statustop, availwidth, st::normalFont->height, _width))) {
		p.setFont(st::normalFont);
		p.setPen((isSong && selected) ? st::mediaInFgSelected : st::mediaInFg);
		Ui::DrawTextLeft(p, nameleft, statustop, _width, _status.text());
	}
	if (datetop >= 0 && clip.intersects(style::rtlrect(nameleft, datetop, _datew, st::normalFont->height, _width))) {
		p.setFont((_msgl && ClickHandler::showAsActive(_msgl))
			? st::normalFont->underline()
			: st::normalFont);
		p.setPen(st::mediaInFg);
		Ui::DrawTextLeft(p, nameleft, datetop, _width, _date, _datew);
	}

	const auto checkDelta = (isSong ? _st.songThumbSize : _st.fileThumbSize)
		+ (isSong ? st::overviewCheckSkip : -st::overviewCheckSkip)
		- st::overviewSmallCheck.size;
	const auto checkLeft = (isSong
		? _st.songPadding.left()
		: 0) + checkDelta;
	const auto checkTop = (isSong
		? _st.songPadding.top()
		: (st::linksBorder + _st.filePadding.top())) + checkDelta;
	paintCheckbox(p, { checkLeft, checkTop }, selected, context);
}

bool Document::elementsAnimating() const {
	if (RadialProgressItem::elementsAnimating()
		|| _name.hasPersistentAnimation()) {
		return true;
	}
	return songLayout()
		&& ItemPlaying(_data, parent()->fullId(), AudioMsgId::Type::Song);
}

void Document::paintThumbnail(
		QPainter &p,
		QRect rthumb,
		bool wthumb,
		bool withExt) {
	if (wthumb) {
		ensureDataMediaCreated();
		const auto good = _data->isSvgImage()
			? _dataMedia->goodThumbnail()
			: nullptr;
		const auto thumbnail = good
			? good
			: _dataMedia->thumbnail();
		const auto blurred = _dataMedia->thumbnailInline();
		if (thumbnail || blurred) {
			if (_thumb.isNull() || (thumbnail && !_thumbLoaded)) {
				_thumbLoaded = (thumbnail != nullptr);
				const auto options = Images::Option::RoundSmall
					| (_thumbLoaded
						? Images::Option()
						: Images::Option::Blur);
				const auto image = thumbnail ? thumbnail : blurred;
				_thumb = image->pixNoCache(
					_thumbw * style::DevicePixelRatio(),
					{
						.options = options,
						.outer = QSize(
							_st.fileThumbSize,
							_st.fileThumbSize),
					});
			}
			p.drawPixmap(rthumb.topLeft(), _thumb);
		} else {
			p.setPen(Qt::NoPen);
			p.setBrush(st::overviewFileThumbBg);
			p.drawRoundedRect(
				rthumb,
				st::roundRadiusSmall,
				st::roundRadiusSmall);
		}
	} else {
		p.setPen(Qt::NoPen);
		p.setBrush(_generic.color);
		p.drawRoundedRect(
			rthumb,
			st::roundRadiusSmall,
			st::roundRadiusSmall);
		if (withExt && !_ext.isEmpty()) {
			p.setFont(st::overviewFileExtFont);
			p.setPen(st::overviewFileExtFg);
			p.drawText(
				rthumb.left() + (rthumb.width() - _extw) / 2,
				rthumb.top()
					+ st::overviewFileExtTop
					+ st::overviewFileExtFont->ascent,
				_ext);
		}
	}
}

QImage Document::dragPreviewImage() {
	ensureDataMediaCreated();
	const auto ratio = style::DevicePixelRatio();
	auto result = QImage(
		QSize(_st.fileThumbSize, _st.fileThumbSize) * ratio,
		QImage::Format_ARGB32_Premultiplied);
	result.setDevicePixelRatio(ratio);
	result.fill(Qt::transparent);

	auto p = QPainter(&result);
	auto hq = PainterHighQualityEnabler(p);
	paintThumbnail(
		p,
		QRect(0, 0, _st.fileThumbSize, _st.fileThumbSize),
		withThumb(),
		true);
	return result;
}

void Document::drawCornerDownload(QPainter &p, bool selected, const PaintContext *context) const {
	if (dataLoaded()
		|| _data->loadedInMediaCache()
		|| selected
		|| context->selecting
		|| !downloadInCorner()) {
		return;
	}
	const auto size = st::overviewSmallCheck.size;
	const auto shift = _st.songThumbSize + st::overviewCheckSkip - size;
	const auto inner = style::rtlrect(_st.songPadding.left() + shift, _st.songPadding.top() + shift, size, size, _width);
	auto pen = st::windowBg->p;
	pen.setWidth(st::lineWidth);
	p.setPen(pen);
	if (selected) {
		p.setBrush(st::msgFileInBgSelected);
	} else {
		p.setBrush(_st.songIconBg);
	}
	{
		auto hq = PainterHighQualityEnabler(p);
		p.drawEllipse(inner);
	}
	const auto icon = [&] {
		if (_data->loading()) {
			return &(selected ? st::overviewSmallCancelSelected : st::overviewSmallCancel);
		}
		return &(selected ? st::overviewSmallDownloadSelected : st::overviewSmallDownload);
	}();
	icon->paintInCenter(p, inner);
	if (_radial && _radial->animating()) {
		const auto rinner = inner.marginsRemoved(QMargins(st::historyAudioRadialLine, st::historyAudioRadialLine, st::historyAudioRadialLine, st::historyAudioRadialLine));
		const auto &fg = selected
			? st::historyFileInIconFgSelected
			: st::historyFileInIconFg;
		_radial->draw(p, rinner, st::historyAudioRadialLine, fg);
	}
}

TextState Document::cornerDownloadTextState(
		QPoint point,
		StateRequest request) const {
	auto result = TextState(parent());
	if (!downloadInCorner()
		|| dataLoaded()
		|| _data->loadedInMediaCache()) {
		return result;
	}
	const auto size = st::overviewSmallCheck.size;
	const auto shift = _st.songThumbSize + st::overviewCheckSkip - size;
	const auto inner = style::rtlrect(_st.songPadding.left() + shift, _st.songPadding.top() + shift, size, size, _width);
	if (inner.contains(point)) {
		result.link = _data->loading() ? _cancell : _savel;
	}
	return result;

}

TextState Document::getState(
		QPoint point,
		StateRequest request) const {
	ensureDataMediaCreated();
	const auto loaded = dataLoaded();

	if (songLayout()) {
		const auto nameleft = _st.songPadding.left() + _st.songThumbSize + _st.songPadding.right();
		const auto nameright = _st.songPadding.left();
		const auto namewidth = std::min(
			_width - nameleft - nameright,
			_name.maxWidth());
		const auto nametop = _st.songNameTop;

		if (const auto state = cornerDownloadTextState(point, request); state.link) {
			return state;
		}

		const auto inner = style::rtlrect(
			_st.songPadding.left(),
			_st.songPadding.top(),
			_st.songThumbSize,
			_st.songThumbSize,
			_width);
		if (inner.contains(point)) {
			const auto link = (!downloadInCorner()
				&& (_data->loading() || _data->uploading()))
				? _cancell
				: (loaded || _dataMedia->canBePlayed())
				? _openl
				: _savel;
			return { parent(), link };
		}
		const auto namerect = style::rtlrect(
			nameleft,
			nametop,
			namewidth,
			st::semiboldFont->height,
			_width);
		if (namerect.contains(point) && !_data->loading()) {
			return { parent(), _namel };
		}
	} else {
		const auto nameleft = _st.fileThumbSize + _st.filePadding.right();
		const auto nameright = 0;
		const auto nametop = st::linksBorder + _st.fileNameTop;
		const auto namewidth = std::min(
			_width - nameleft - nameright,
			_name.maxWidth());
		const auto datetop = st::linksBorder + _st.fileDateTop;

		const auto rthumb = style::rtlrect(
			0,
			st::linksBorder + _st.filePadding.top(),
			_st.fileThumbSize,
			_st.fileThumbSize,
			_width);

		if (rthumb.contains(point)) {
			const auto link = (activeLoading() || _data->uploading())
				? _cancell
				: loaded
				? _openl
				: _savel;
			return { parent(), link };
		}

		if (_data->status != FileUploadFailed) {
			auto daterect = style::rtlrect(
				nameleft,
				datetop,
				_datew,
				st::normalFont->height,
				_width);
			if (daterect.contains(point)) {
				return { parent(), _msgl };
			}
		}
		if (!activeLoading() && !_data->isNull()) {
			auto leftofnamerect = style::rtlrect(
				0,
				st::linksBorder,
				nameleft,
				_height - st::linksBorder,
				_width);
			if (loaded && leftofnamerect.contains(point)) {
				return { parent(), _namel };
			}
			const auto namerect = style::rtlrect(
				nameleft,
				nametop,
				namewidth,
				st::semiboldFont->height,
				_width);
			if (namerect.contains(point)) {
				return { parent(), _namel };
			}
		}
	}
	return {};
}

bool Document::selectionConsumesClick(QPoint point) const {
	if (!songLayout()) {
		return true;
	}
	if (const auto state = cornerDownloadTextState(point, StateRequest());
		state.link) {
		return false;
	}
	const auto inner = style::rtlrect(
		_st.songPadding.left(),
		_st.songPadding.top(),
		_st.songThumbSize,
		_st.songThumbSize,
		_width);
	return !inner.contains(point);
}

const style::RoundCheckbox &Document::checkboxStyle() const {
	return st::overviewSmallCheck;
}

bool Document::songLayout() const {
	return !_forceFileLayout && _data->isSong();
}

void Document::ensureDataMediaCreated() const {
	if (_dataMedia) {
		return;
	}
	_dataMedia = _data->createMediaView();
	_dataMedia->thumbnailWanted(parent()->fullId());
	if (_data->isSvgImage()) {
		_dataMedia->goodThumbnailWanted();
		Data::DocumentMedia::CheckGoodThumbnail(_data);
	}
	delegate()->registerHeavyItem(this);
}

void Document::clearHeavyPart() {
	_dataMedia = nullptr;
}

auto Document::externalLoading() const
-> std::optional<DocumentExternalLoading> {
	return _externalLoading ? _externalLoading() : std::nullopt;
}

bool Document::activeLoading() const {
	return externalLoading().has_value() || _data->loading();
}

float64 Document::dataProgress() const {
	if (const auto external = externalLoading()) {
		return (external->total > 0)
			? std::clamp(
				external->ready / float64(external->total),
				0.,
				1.)
			: 0.;
	}
	ensureDataMediaCreated();
	return _dataMedia->progress();
}

bool Document::dataFinished() const {
	return !activeLoading();
}

bool Document::dataLoaded() const {
	if (externalLoading()) {
		return false;
	}
	ensureDataMediaCreated();
	return _dataMedia->loaded();
}

bool Document::iconAnimated() const {
	return songLayout()
		|| !dataLoaded()
		|| (_radial && _radial->animating());
}

bool Document::withThumb() const {
	return !songLayout()
		&& (_data->hasThumbnail() || _data->isSvgImage());
}

bool Document::updateStatusText() {
	auto showPause = false;
	auto statusSize = int64();
	auto realDuration = TimeId();
	const auto external = externalLoading();
	if (external) {
		statusSize = external->ready;
	} else if (_data->status == FileDownloadFailed
		|| _data->status == FileUploadFailed) {
		statusSize = Ui::FileStatusSizeFailed;
	} else if (_data->uploading()) {
		statusSize = _data->uploadingData->offset;
	} else if (_data->loading()) {
		statusSize = _data->loadOffset();
	} else if (dataLoaded()) {
		statusSize = Ui::FileStatusSizeLoaded;
	} else {
		statusSize = Ui::FileStatusSizeReady;
	}

	const auto isSong = songLayout();
	if (isSong) {
		const auto state = Media::Player::instance()->getState(AudioMsgId::Type::Song);
		if (state.id == AudioMsgId(_data, parent()->fullId(), state.id.externalPlayId()) && !Media::Player::IsStoppedOrStopping(state.state)) {
			statusSize = -1 - (state.position / state.frequency);
			realDuration = (state.length / state.frequency);
			showPause = Media::Player::ShowPauseIcon(state.state);
		}
		if (!showPause && (state.id == AudioMsgId(_data, parent()->fullId(), state.id.externalPlayId())) && Media::Player::instance()->isSeeking(AudioMsgId::Type::Song)) {
			showPause = true;
		}
	}

	if (statusSize != _status.size()) {
		_status.update(
			statusSize,
			external ? external->total : _data->size,
			isSong ? (_data->duration() / 1000) : -1,
			realDuration);
	}
	return showPause;
}

Link::Link(
	not_null<Delegate*> delegate,
	not_null<HistoryItem*> parent,
	Data::Media *media)
: ItemBase(delegate, parent)
, _text(st::msgMinWidth) {
	AddComponents(Info::Bit());

	auto textWithEntities = parent->originalText();
	QString mainUrl;
	_page = media ? media->webpage() : nullptr;
	auto pageShown = false;

	auto text = textWithEntities.text;
	const auto &entities = textWithEntities.entities;
	int32 from = 0, till = text.size(), lnk = entities.size();
	for (const auto &entity : entities) {
		auto type = entity.type();
		if (type != EntityType::Url && type != EntityType::CustomUrl && type != EntityType::Email) {
			continue;
		}
		const auto customUrl = entity.data();
		const auto entityText = text.mid(entity.offset(), entity.length());
		const auto url = customUrl.isEmpty() ? entityText : customUrl;
		const auto linkType = (type != EntityType::CustomUrl)
			? type
			: customUrl.isEmpty()
			? EntityType::Url
			: EntityType::CustomUrl;
		if (_links.empty()) {
			mainUrl = url;
		}
		if (_page && !pageShown && type == EntityType::Url) {
			pageShown = UrlMatchesWebPage(_page, url);
		}
		_links.push_back(LinkEntry(url, entityText, linkType));
	}
	if (_links.empty()) {
		if (const auto media = parent->media()) {
			if (const auto webpage = media->webpage()) {
				if (!webpage->displayUrl.isEmpty()
					&& !webpage->url.isEmpty()) {
					_links.push_back(LinkEntry(
						webpage->displayUrl,
						webpage->url,
						EntityType::Url));
					pageShown = true;
				}
			}
		}
	}
	while (lnk > 0 && till > from) {
		--lnk;
		const auto &entity = entities.at(lnk);
		auto type = entity.type();
		if (type != EntityType::Url && type != EntityType::CustomUrl && type != EntityType::Email) {
			++lnk;
			break;
		}
		int32 afterLinkStart = entity.offset() + entity.length();
		if (till > afterLinkStart) {
			if (!QRegularExpression(u"^[,.\\s_=+\\-;:`'\"\\(\\)\\[\\]\\{\\}<>*&^%\\$#@!\\\\/]+$"_q).match(text.mid(afterLinkStart, till - afterLinkStart)).hasMatch()) {
				++lnk;
				break;
			}
		}
		till = entity.offset();
	}
	if (!lnk) {
		if (QRegularExpression(u"^[,.\\s\\-;:`'\"\\(\\)\\[\\]\\{\\}<>*&^%\\$#@!\\\\/]+$"_q).match(text.mid(from, till - from)).hasMatch()) {
			till = from;
		}
	}

	const auto mainType = _page
		? (pageShown ? EntityType::Url : EntityType::CustomUrl)
		: _links.empty()
		? EntityType::Url
		: _links.front().type;
	const auto createHandler = [=](const QString &url) {
		return MakeUrlHandler(url, mainType);
	};
	if (_page) {
		mainUrl = _page->url;
		if (_page->document) {
			_photol = std::make_shared<DocumentOpenClickHandler>(
				_page->document,
				crl::guard(this, [=](FullMsgId id) {
					delegate->openDocument(_page->document, id);
				}),
				parent->fullId());
		} else if (_page->photo) {
			if (_page->type == WebPageType::Profile
				|| _page->type == WebPageType::Video) {
				_photol = createHandler(_page->url);
			} else if (_page->type == WebPageType::Photo
				|| _page->type == WebPageType::Document
				|| _page->siteName == u"Twitter"_q
				|| _page->siteName == u"Facebook"_q) {
				_photol = std::make_shared<PhotoOpenClickHandler>(
					_page->photo,
					crl::guard(this, [=](FullMsgId id) {
						delegate->openPhoto(_page->photo, id);
					}),
					parent->fullId());
			} else {
				_photol = createHandler(_page->url);
			}
		} else {
			_photol = createHandler(_page->url);
		}
	} else if (!mainUrl.isEmpty()) {
		_photol = createHandler(mainUrl);
	}

	if (from >= till && _page) {
		text = _page->description.text;
		from = 0;
		till = text.size();
	}
	if (till > from) {
		TextParseOptions opts = { TextParseMultiline, int32(st::linksMaxWidth), 3 * st::normalFont->height, Qt::LayoutDirectionAuto };
		_text.setText(st::defaultTextStyle, text.mid(from, till - from), opts);
	}
	int32 tw = 0, th = 0;
	if (_page && _page->photo) {
		const auto photo = _page->photo;
		if (photo->hasExact(Data::PhotoSize::Small)
			|| photo->hasExact(Data::PhotoSize::Thumbnail)) {
			photo->load(Data::PhotoSize::Small, parent->fullId());
		}
		tw = style::ConvertScale(photo->width());
		th = style::ConvertScale(photo->height());
	} else if (_page && _page->document && _page->document->hasThumbnail()) {
		_page->document->loadThumbnail(parent->fullId());
		const auto &location = _page->document->thumbnailLocation();
		tw = style::ConvertScale(location.width());
		th = style::ConvertScale(location.height());
	}
	if (tw > st::linksPhotoSize) {
		if (th > tw) {
			th = th * st::linksPhotoSize / tw;
			tw = st::linksPhotoSize;
		} else if (th > st::linksPhotoSize) {
			tw = tw * st::linksPhotoSize / th;
			th = st::linksPhotoSize;
		}
	}
	_pixw = std::max(tw, 1);
	_pixh = std::max(th, 1);

	if (_page) {
		_title = _page->title;
	}

	auto parts = QStringView(mainUrl).split('/');
	if (!parts.isEmpty()) {
		auto domain = parts.at(0);
		if (parts.size() > 2 && domain.endsWith(':') && parts.at(1).isEmpty()) { // http:// and others
			domain = parts.at(2);
		}

		parts = domain.split('@').constLast().split('.', Qt::SkipEmptyParts);
		if (parts.size() > 1) {
			_letter = parts.at(parts.size() - 2).at(0).toUpper();
			if (_title.isEmpty()) {
				_title.reserve(parts.at(parts.size() - 2).size());
				_title.append(_letter).append(parts.at(parts.size() - 2).mid(1));
			}
		}
	}
	_titlew = st::semiboldFont->width(_title);

	setupLinks(textWithEntities, mainUrl, mainType);

	if (parent->hideLinks()) {
		const auto peer = parent->history()->peer->migrateToOrMe();
		if (!peer->barSettings()) {
			peer->session().api().requestPeerSettings(peer);
		}
	}
}

void Link::setupLinks(
		const TextWithEntities &text,
		const QString &mainUrl,
		EntityType mainType) {
	const auto page = _page;
	const auto ivCapable = [=](const QString &url) {
		return Iv::PreferForUri(url)
			|| (page && page->iv && UrlMatchesWebPage(page, url));
	};
	const auto makeHandler = [&](
			const QString &url,
			bool iv,
			EntityType type) {
		return (iv && type == EntityType::Url)
			? ClickHandlerPtr(std::make_shared<IvLink>(page, text, url))
			: MakeUrlHandler(url, type);
	};
	static const auto kLinkOptions = TextParseOptions{
		0,
		0,
		0,
		Qt::LayoutDirectionAuto,
	};
	for (auto &link : _links) {
		const auto iv = (link.type == EntityType::CustomUrl)
			? Iv::PreferForUri(link.url)
			: (link.type == EntityType::Url) && ivCapable(link.url);
		link.handler = makeHandler(link.url, iv, link.type);
		auto markup = iv
			? Ui::Text::IconEmoji(&st::overviewLinkIvIcon)
			: TextWithEntities();
		const auto offset = int(markup.text.size());
		markup.append(link.display);
		markup.entities.push_back({
			EntityType::CustomUrl,
			offset,
			int(link.display.size()),
			link.url,
		});
		link.text.setMarkedText(st::defaultTextStyle, markup, kLinkOptions);
		link.text.setLink(1, link.handler);
	}

	const auto titleUrl = !mainUrl.isEmpty()
		? mainUrl
		: (page ? page->url : QString());
	if (!titleUrl.isEmpty()) {
		_titlel = makeHandler(titleUrl, ivCapable(titleUrl), mainType);
	}

	const auto mainIv = !mainUrl.isEmpty() && ivCapable(mainUrl);
	if (mainIv && mainType != EntityType::Url) {
		_photol = MakeUrlHandler(mainUrl, mainType);
	} else if (mainIv) {
		const auto previous = _photol;
		_photol = std::make_shared<LambdaClickHandler>([=](
				ClickContext context) {
			const auto my = context.other.value<ClickHandlerContext>();
			if (const auto controller = my.sessionWindow.get()) {
				OpenPreferringIv(
					controller,
					page,
					text,
					mainUrl,
					context.other);
			} else if (previous) {
				previous->onClick(context);
			}
		});
	}
}

void Link::initDimensions() {
	_maxw = st::linksMaxWidth;
	_minh = 0;
	if (!_title.isEmpty()) {
		_minh += st::semiboldFont->height;
	}
	if (!_text.isEmpty()) {
		_minh += std::min(
			3 * st::normalFont->height,
			_text.countHeight(_maxw
				- st::linksPhotoSize
				- st::linksPhotoPadding));
	}
	_minh += _links.size() * st::normalFont->height;
	_minh = std::max(_minh, int32(st::linksPhotoSize))
		+ st::linksMargin.top()
		+ st::linksMargin.bottom()
		+ st::linksBorder;
}

int32 Link::resizeGetHeight(int32 width) {
	_width = std::min(width, _maxw);
	int32 w = _width - st::linksPhotoSize - st::linksPhotoPadding;
	for (const auto &link : _links) {
		if (link.type == EntityType::CustomUrl) {
			continue;
		}
		if (const auto handler = std::dynamic_pointer_cast<TextClickHandler>(
				link.handler)) {
			handler->setFullDisplayed(w >= link.text.maxWidth());
		}
	}

	_height = 0;
	if (!_title.isEmpty()) {
		_height += st::semiboldFont->height;
	}
	if (!_text.isEmpty()) {
		_height += std::min(
			3 * st::normalFont->height,
			_text.countHeight(_width
				- st::linksPhotoSize
				- st::linksPhotoPadding));
	}
	_height += _links.size() * st::normalFont->height;
	_height = std::max(_height, int32(st::linksPhotoSize))
		+ st::linksMargin.top()
		+ st::linksMargin.bottom()
		+ st::linksBorder;
	return _height;
}

void Link::paint(
		QPainter &p,
		const QRect &clip,
		TextSelection selection,
		const PaintContext *context) {
	auto selected = (selection == FullSelection);

	const auto pixLeft = 0;
	const auto pixTop = st::linksMargin.top() + st::linksBorder;
	if (clip.intersects(style::rtlrect(0, pixTop, st::linksPhotoSize, st::linksPhotoSize, _width))) {
		validateThumbnail();
		if (!_thumbnail.isNull()) {
			p.drawPixmap(pixLeft, pixTop, _thumbnail);
		}
	}

	const auto left = st::linksPhotoSize + st::linksPhotoPadding;
	const auto w = _width - left;
	auto top = [&] {
		if (!_title.isEmpty() && _text.isEmpty() && _links.size() == 1) {
			return pixTop + (st::linksPhotoSize - st::semiboldFont->height - st::normalFont->height) / 2;
		}
		return st::linksTextTop;
	}();

	p.setPen(st::linksTextFg);
	p.setFont(st::semiboldFont);
	if (!_title.isEmpty()) {
		if (clip.intersects(style::rtlrect(
				left,
				top,
				std::min(w, _titlew),
				st::semiboldFont->height,
				_width))) {
			Ui::DrawTextLeft(
				p,
				left,
				top,
				_width,
				(w < _titlew) ? st::semiboldFont->elided(_title, w) : _title);
		}
		top += st::semiboldFont->height;
	}
	p.setFont(st::msgFont);
	if (!_text.isEmpty()) {
		int32 h = std::min(st::normalFont->height * 3, _text.countHeight(w));
		if (clip.intersects(style::rtlrect(left, top, w, h, _width))) {
			_text.drawLeftElided(p, left, top, w, _width, 3);
		}
		top += h;
	}

	p.setPen(st::windowActiveTextFg);
	for (const auto &link : _links) {
		const auto width = link.text.maxWidth();
		if (clip.intersects(style::rtlrect(
				left,
				top,
				std::min(w, width),
				st::normalFont->height,
				_width))) {
			link.text.drawLeftElided(p, left, top, w, _width);
		}
		top += st::normalFont->height;
	}

	QRect border(style::rtlrect(left, 0, w, st::linksBorder, _width));
	if (!context->skipBorder && clip.intersects(border)) {
		p.fillRect(clip.intersected(border), st::linksBorderFg);
	}

	const auto checkDelta = st::linksPhotoSize + st::overviewCheckSkip
		- st::overviewSmallCheck.size;
	const auto checkLeft = pixLeft + checkDelta;
	const auto checkTop = pixTop + checkDelta;
	paintCheckbox(p, { checkLeft, checkTop }, selected, context);
}

bool Link::elementsAnimating() const {
	if (_text.hasPersistentAnimation()) {
		return true;
	}
	for (const auto &link : _links) {
		if (link.text.hasPersistentAnimation()) {
			return true;
		}
	}
	return false;
}

void Link::validateThumbnail() {
	if (!_thumbnail.isNull() && !_thumbnailBlurred) {
		return;
	}
	const auto size = QSize(_pixw, _pixh);
	const auto outer = QSize(st::linksPhotoSize, st::linksPhotoSize);
	if (_page && _page->photo) {
		using Data::PhotoSize;
		ensurePhotoMediaCreated();
		const auto args = Images::PrepareArgs{
			.options = Images::Option::RoundSmall,
			.outer = outer,
		};
		if (const auto thumbnail = _photoMedia->image(PhotoSize::Thumbnail)) {
			_thumbnail = thumbnail->pixSingle(size, args);
			_thumbnailBlurred = false;
		} else if (const auto large = _photoMedia->image(PhotoSize::Large)) {
			_thumbnail = large->pixSingle(size, args);
			_thumbnailBlurred = false;
		} else if (const auto small = _photoMedia->image(PhotoSize::Small)) {
			_thumbnail = small->pixSingle(size, args);
			_thumbnailBlurred = false;
		} else if (const auto blurred = _photoMedia->thumbnailInline()) {
			_thumbnail = blurred->pixSingle(size, args.blurred());
			return;
		} else {
			return;
		}
		_photoMedia = nullptr;
		delegate()->unregisterHeavyItem(this);
	} else if (_page && _page->document && _page->document->hasThumbnail()) {
		ensureDocumentMediaCreated();
		const auto args = Images::PrepareArgs{
			.options = (_page->document->isVideoMessage()
				? Images::Option::RoundCircle
				: Images::Option::RoundSmall),
			.outer = outer,
		};
		if (const auto thumbnail = _documentMedia->thumbnail()) {
			_thumbnail = thumbnail->pixSingle(size, args);
			_thumbnailBlurred = false;
		} else if (const auto blurred = _documentMedia->thumbnailInline()) {
			_thumbnail = blurred->pixSingle(size, args.blurred());
			return;
		} else {
			return;
		}
		_documentMedia = nullptr;
		delegate()->unregisterHeavyItem(this);
	} else {
		const auto size = QSize(st::linksPhotoSize, st::linksPhotoSize);
		_thumbnail = QPixmap(size * style::DevicePixelRatio());
		_thumbnail.fill(Qt::transparent);
		auto p = QPainter(&_thumbnail);
		const auto index = _letter.isEmpty()
			? 0
			: (_letter[0].unicode() % 4);
		const auto fill = [&](style::color color, Ui::CachedRoundCorners corners) {
			auto pixRect = QRect(
				0,
				0,
				st::linksPhotoSize,
				st::linksPhotoSize);
			Ui::FillRoundRect(p, pixRect, color, corners);
		};
		switch (index) {
		case 0: fill(st::msgFile1Bg, Ui::Doc1Corners); break;
		case 1: fill(st::msgFile2Bg, Ui::Doc2Corners); break;
		case 2: fill(st::msgFile3Bg, Ui::Doc3Corners); break;
		case 3: fill(st::msgFile4Bg, Ui::Doc4Corners); break;
		}

		if (!_letter.isEmpty()) {
			p.setFont(st::linksLetterFont);
			p.setPen(st::linksLetterFg);
			p.drawText(
				QRect(0, 0, st::linksPhotoSize, st::linksPhotoSize),
				_letter,
				style::al_center);
		}
		_thumbnailBlurred = false;
	}
}

void Link::ensurePhotoMediaCreated() {
	if (_photoMedia) {
		return;
	}
	_photoMedia = _page->photo->createMediaView();
	_photoMedia->wanted(Data::PhotoSize::Small, parent()->fullId());
	delegate()->registerHeavyItem(this);
}

void Link::ensureDocumentMediaCreated() {
	if (_documentMedia) {
		return;
	}
	_documentMedia = _page->document->createMediaView();
	_documentMedia->thumbnailWanted(parent()->fullId());
	delegate()->registerHeavyItem(this);
}

void Link::clearHeavyPart() {
	_photoMedia = nullptr;
	_documentMedia = nullptr;
}

TextState Link::getState(
		QPoint point,
		StateRequest request) const {
	int32 left = st::linksPhotoSize + st::linksPhotoPadding, top = st::linksMargin.top() + st::linksBorder, w = _width - left;
	const auto linksHidden = parent()->hideLinks();
	if (style::rtlrect(0, top, st::linksPhotoSize, st::linksPhotoSize, _width).contains(point)) {
		return { parent(), linksHidden ? nullptr : _photol };
	}

	if (!_title.isEmpty() && _text.isEmpty() && _links.size() == 1) {
		top += (st::linksPhotoSize - st::semiboldFont->height - st::normalFont->height) / 2;
	}
	if (!_title.isEmpty()) {
		if (style::rtlrect(
				left,
				top,
				std::min(w, _titlew),
				st::semiboldFont->height,
				_width).contains(point)) {
			return { parent(), linksHidden ? nullptr : _titlel };
		}
		top += st::webPageTitleFont->height;
	}
	if (!_text.isEmpty()) {
		top += std::min(st::normalFont->height * 3, _text.countHeight(w));
	}
	for (const auto &link : _links) {
		const auto width = link.text.maxWidth();
		if (style::rtlrect(
				left,
				top,
				std::min(w, width),
				st::normalFont->height,
				_width).contains(point)) {
			// The chat keeps e-mails of such messages clickable.
			const auto hidden = linksHidden
				&& (link.type != EntityType::Email);
			return { parent(), hidden ? nullptr : link.handler };
		}
		top += st::normalFont->height;
	}
	return {};
}

const style::RoundCheckbox &Link::checkboxStyle() const {
	return st::overviewSmallCheck;
}

Link::LinkEntry::LinkEntry(
	const QString &url,
	const QString &display,
	EntityType type)
: url(url)
, display(display)
, type(type) {
}

// Copied from inline_bot_layout_internal.
Gif::Gif(
	not_null<Delegate*> delegate,
	not_null<HistoryItem*> parent,
	not_null<DocumentData*> gif)
: RadialProgressItem(delegate, parent)
, _data(gif)
, _spoiler(parent->isMediaSensitive()
	? std::make_unique<Ui::SpoilerAnimation>([=] {
		delegate->repaintItem(this);
	})
	: nullptr)
, _sensitiveSpoiler(parent->isMediaSensitive() ? 1 : 0) {
	setDocumentLinks(_data, true);
	if (_sensitiveSpoiler) {
		_openl = HistoryView::MakeSensitiveMediaLink(
			std::make_shared<LambdaClickHandler>(crl::guard(this, [=] {
				clearSpoiler();
				setDocumentLinks(_data, true);
			})),
			parent);
	}
	_data->loadThumbnail(parent->fullId());
}

Gif::~Gif() = default;

int Gif::contentWidth() const {
	if (_data->dimensions.width() > 0) {
		return _data->dimensions.width();
	}
	return style::ConvertScale(_data->thumbnailLocation().width());
}

int Gif::contentHeight() const {
	if (_data->dimensions.height() > 0) {
		return _data->dimensions.height();
	}
	return style::ConvertScale(_data->thumbnailLocation().height());
}

void Gif::initDimensions() {
	int32 w = contentWidth(), h = contentHeight();
	if (w <= 0 || h <= 0) {
		_maxw = 0;
	} else {
		w = w * st::inlineMediaHeight / h;
		_maxw = std::max(w, int32(st::inlineResultsMinWidth));
	}
	_minh = st::inlineMediaHeight + st::inlineResultsSkip;
}

int32 Gif::resizeGetHeight(int32 width) {
	_width = width;
	_height = _minh;
	return _height;
}

QSize Gif::countFrameSize() const {
	const auto animating = (_gif && _gif->ready());
	auto framew = animating ? _gif->width() : contentWidth();
	auto frameh = animating ? _gif->height() : contentHeight();
	const auto height = st::inlineMediaHeight;
	const auto maxSize = st::maxStickerSize;
	if (framew <= 0 || frameh <= 0) {
		framew = contentWidth();
		frameh = contentHeight();
	}
	if (framew <= 0 || frameh <= 0) {
		return { _width, height };
	}
	if (framew * height > frameh * _width) {
		if (framew < maxSize || frameh > height) {
			if (frameh > height || (framew * height / frameh) <= maxSize) {
				framew = framew * height / frameh;
				frameh = height;
			} else {
				frameh = int32(frameh * maxSize) / framew;
				framew = maxSize;
			}
		}
	} else {
		if (frameh < maxSize || framew > _width) {
			if (framew > _width || (frameh * _width / framew) <= maxSize) {
				frameh = frameh * _width / framew;
				framew = _width;
			} else {
				framew = int32(framew * maxSize) / frameh;
				frameh = maxSize;
			}
		}
	}
	return QSize(framew, frameh);
}

void Gif::clipCallback(Media::Clip::Notification notification) {
	using namespace Media::Clip;
	switch (notification) {
	case Notification::Reinit: {
		if (_gif) {
			if (_gif->state() == State::Error) {
				_gif.setBad();
			} else if (_gif->ready() && !_gif->started()) {
				const auto size = QSize(_gif->width(), _gif->height());
				if (!ValidFrameSize(size, kMaxInlineArea)) {
					_inlineOverCap = true;
					_gif.reset();
				} else {
					_gif->start({
						.frame = countFrameSize(),
						.outer = { _width, st::inlineMediaHeight },
					});
				}
			} else if (_gif->autoPausedGif()
					&& !delegate()->itemVisible(this)) {
				clearHeavyPart();
			}
		}

		update();
	} break;

	case Notification::Repaint: {
		if (_gif && !_gif->currentDisplayed()) {
			update();
		}
	} break;
	}
}

void Gif::clearSpoiler() {
	if (_spoiler) {
		_spoiler = nullptr;
		_sensitiveSpoiler = false;
		_thumb = QImage();
		_thumbGood = false;
		delegate()->repaintItem(this);
	}
}

void Gif::maybeClearSensitiveSpoiler() {
	if (_sensitiveSpoiler) {
		clearSpoiler();
		setDocumentLinks(_data);
	}
}

void Gif::validateThumbnail(
		Image *image,
		QSize size,
		QSize frame,
		bool good) {
	if (!image || (_thumbGood && !good)) {
		return;
	} else if ((_thumb.size() == size * style::DevicePixelRatio())
		&& (_thumbGood || !good)) {
		return;
	}
	_thumbGood = good;
	_thumb = image->pixNoCache(
		frame * style::DevicePixelRatio(),
		{
			.options = (good ? Images::Option() : Images::Option::Blur),
			.outer = size,
		}).toImage();
}

void Gif::prepareThumbnail(QSize size, QSize frame) {
	const auto document = _data;
	Assert(document != nullptr);

	ensureDataMediaCreated();
	if (!_spoiler) {
		validateThumbnail(_dataMedia->thumbnail(), size, frame, true);
	}
	validateThumbnail(_dataMedia->thumbnailInline(), size, frame, false);
}

void Gif::paint(
		QPainter &p,
		const QRect &clip,
		TextSelection selection,
		const PaintContext *context) {
	const auto document = _data;
	ensureDataMediaCreated();
	const auto preview = Data::VideoPreviewState(_dataMedia.get());
	preview.automaticLoad(getItem()->fullId());

	const auto displayLoading = !preview.usingThumbnail()
		&& document->displayLoading();
	const auto loaded = preview.loaded();
	const auto loading = preview.loading();
	if (loaded
		&& !_gif
		&& !_gif.isBad()
		&& !_inlineOverCap
		&& CanPlayInline(document)) {
		auto that = const_cast<Gif*>(this);
		that->_gif = preview.makeAnimation([=](
				Media::Clip::Notification notification) {
			that->clipCallback(notification);
		});
	}

	const auto animating = !_spoiler && (_gif && _gif->started());
	if (displayLoading) {
		ensureRadial();
		if (!_radial->animating()) {
			_radial->start(dataProgress());
		}
	}
	const auto radial = isRadialAnimation();

	const auto frame = countFrameSize();
	const auto r = QRect(0, 0, _width, st::inlineMediaHeight);
	if (animating) {
		const auto pixmap = _gif->current({
			.frame = frame,
			.outer = r.size(),
		}, context->paused ? 0 : context->ms);
		if (_thumb.isNull()) {
			_thumb = pixmap;
			_thumbGood = true;
		}
		p.drawImage(r.topLeft(), pixmap);
	} else {
		prepareThumbnail(r.size(), frame);
		if (_thumb.isNull()) {
			p.fillRect(r, st::overviewPhotoBg);
		} else {
			p.drawImage(r.topLeft(), _thumb);
		}
	}

	if (_spoiler) {
		const auto paused = context->paused || On(PowerSaving::kChatSpoiler);
		Ui::FillSpoilerRect(
			p,
			r,
			Ui::DefaultImageSpoiler().frame(
				_spoiler->index(context->ms, paused)));

		if (_sensitiveSpoiler) {
			PaintSensitiveTag(p, r);
		}
	}

	const auto selected = (selection == FullSelection);

	if (radial
		|| _gif.isBad()
		|| (!_gif && !loaded && !loading && !preview.usingThumbnail())) {
		const auto radialOpacity = (radial && loaded)
			? _radial->opacity()
			: 1.;
		p.fillRect(r, st::msgDateImgBg);

		p.setOpacity(radialOpacity);
		auto icon = [&] {
			if (radial || loading) {
				return &st::historyFileInCancel;
			} else if (loaded) {
				return &st::historyFileInPlay;
			}
			return &st::historyFileInDownload;
		}();
		const auto size = st::overviewVideoRadialSize;
		QRect inner(
			(r.width() - size) / 2,
			(r.height() - size) / 2,
			size,
			size);
		icon->paintInCenter(p, inner);
		if (radial) {
			p.setOpacity(1);
			const auto margin = st::msgFileRadialLine;
			const auto rinner = inner
				- QMargins(margin, margin, margin, margin);
			const auto &bg = selected
				? st::historyFileInRadialFgSelected
				: st::historyFileInRadialFg;
			_radial->draw(p, rinner, st::msgFileRadialLine, bg);
		}
	}

	const auto checkDelta = st::overviewCheckSkip + st::overviewCheck.size;
	const auto checkLeft = _width - checkDelta;
	const auto checkTop = st::overviewCheckSkip;
	paintCheckbox(p, { checkLeft, checkTop }, selected, context);
}

bool Gif::elementsAnimating() const {
	return RadialProgressItem::elementsAnimating()
		|| (_spoiler != nullptr)
		|| (_gif && _gif->started());
}

void Gif::update() {
	delegate()->repaintItem(this);
}

void Gif::ensureDataMediaCreated() const {
	if (_dataMedia) {
		return;
	}
	_dataMedia = _data->createMediaView();
	_dataMedia->goodThumbnailWanted();
	_dataMedia->thumbnailWanted(parent()->fullId());
	delegate()->registerHeavyItem(this);
}

void Gif::clearHeavyPart() {
	_gif.reset();
	_dataMedia = nullptr;
}

void Gif::setPosition(int32 position) {
	AbstractLayoutItem::setPosition(position);
	if (position < 0) {
		_gif.reset();
	}
}

float64 Gif::dataProgress() const {
	ensureDataMediaCreated();
	return _dataMedia->progress();
}

bool Gif::dataFinished() const {
	return !_data->loading();
}

bool Gif::dataLoaded() const {
	ensureDataMediaCreated();
	const auto preview = Data::VideoPreviewState(_dataMedia.get());
	return preview.loaded();
}

bool Gif::iconAnimated() const {
	return true;
}

TextState Gif::getState(
		QPoint point,
		StateRequest request) const {
	if (hasPoint(point)) {
		const auto link = (_data->loading() || _data->uploading())
			? _cancell
			: dataLoaded()
			? _openl
			: _savel;
		return { parent(), link };
	}
	return {};
}

void Gif::updateStatusText() {
	auto statusSize = int64();
	if (_data->status == FileDownloadFailed || _data->status == FileUploadFailed) {
		statusSize = Ui::FileStatusSizeFailed;
	} else if (_data->uploading()) {
		statusSize = _data->uploadingData->offset;
	} else if (dataLoaded()) {
		statusSize = Ui::FileStatusSizeLoaded;
	} else {
		statusSize = Ui::FileStatusSizeReady;
	}
	if (statusSize != _status.size()) {
		auto status = statusSize;
		auto size = _data->size;
		if (statusSize >= 0 && statusSize < 0xFF000000LL) {
			size = status;
			status = Ui::FileStatusSizeReady;
		}
		_status.update(status, size, -1, 0);
		_status.setSize(statusSize);
	}
}

} // namespace Overview::Layout
