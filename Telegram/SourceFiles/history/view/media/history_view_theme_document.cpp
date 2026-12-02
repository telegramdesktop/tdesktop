/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/media/history_view_theme_document.h"

#include "apiwrap.h"
#include "base/qthelp_url.h"
#include "base/unixtime.h"
#include "boxes/background_preview_box.h"
#include "boxes/gift_onchain_offer_box.h"
#include "boxes/star_gift_onchain_withdraw_box.h"
#include "core/click_handler_types.h"
#include "core/local_url_handlers.h"
#include "data/stickers/data_custom_emoji.h"
#include "data/data_changes.h"
#include "data/data_document.h"
#include "data/data_document_media.h"
#include "data/data_file_click_handler.h"
#include "data/data_file_origin.h"
#include "data/data_session.h"
#include "data/data_wall_paper.h"
#include "history/view/media/history_view_sticker_player_abstract.h"
#include "history/view/history_view_cursor_state.h"
#include "history/view/history_view_element.h"
#include "history/history.h"
#include "history/history_gift_onchain_offer.h"
#include "history/history_item.h"
#include "history/history_item_components.h"
#include "info/peer_gifts/info_peer_gifts_common.h"
#include "lang/lang_keys.h"
#include "lang/lang_tag.h"
#include "main/main_session.h"
#include "ui/boxes/confirm_box.h"
#include "ui/chat/chat_style.h"
#include "ui/chat/chat_theme.h"
#include "ui/effects/premium_stars.h"
#include "ui/text/format_values.h"
#include "ui/text/text_utilities.h"
#include "ui/cached_round_corners.h"
#include "ui/painter.h"
#include "ui/top_background_gradient.h"
#include "ui/ui_utility.h"
#include "window/themes/window_theme.h"
#include "window/section_widget.h"
#include "window/window_session_controller.h"

#include "styles/style_chat.h"
#include "styles/style_credits.h"

#include <QtCore/QDateTime>

namespace HistoryView {
namespace {

[[nodiscard]] bool WallPaperRevertable(
		not_null<PeerData*> peer,
		const Data::WallPaper &paper) {
	if (!peer->wallPaperOverriden()) {
		return false;
	}
	const auto now = peer->wallPaper();
	return now && now->equals(paper);
}

[[nodiscard]] bool WallPaperRevertable(not_null<HistoryItem*> item) {
	const auto media = item->media();
	const auto paper = media ? media->paper() : nullptr;
	return paper
		&& media->paperForBoth()
		&& WallPaperRevertable(item->history()->peer, *paper);
}

[[nodiscard]] rpl::producer<bool> WallPaperRevertableValue(
		not_null<HistoryItem*> item) {
	const auto media = item->media();
	const auto paper = media ? media->paper() : nullptr;
	if (!paper || !media->paperForBoth()) {
		return rpl::single(false);
	}
	const auto peer = item->history()->peer;
	return peer->session().changes().peerFlagsValue(
		peer,
		Data::PeerUpdate::Flag::ChatWallPaper
	) | rpl::map([peer, paper = *paper] {
		return WallPaperRevertable(peer, paper);
	});
}

[[nodiscard]] Info::PeerGifts::GiftBadge OnchainOfferRibbon(
		const Data::UniqueGift &unique,
		not_null<const HistoryServiceGiftOnchainOffer*> offer) {
	const auto white = QColor(255, 255, 255);
	const auto state = ComputeGiftOnchainOfferState(
		offer,
		base::unixtime::now());
	const auto accepted = (state == GiftOnchainOfferState::Accepted);
	if (accepted && !offer->buyer) {
		return {
			.text = tr::lng_gift_sold_tag(tr::now),
			.bg1 = Info::PeerGifts::BurnedBadgeBg(),
			.fg = white,
			.small = true,
		};
	}
	return {
		.text = (accepted
			? tr::lng_gift_bought_tag(tr::now)
			: (QChar('#') + Lang::FormatCountDecimal(unique.number))),
		.bg1 = unique.backdrop.edgeColor,
		.bg2 = unique.backdrop.patternColor,
		.fg = white,
		.small = true,
	};
}

[[nodiscard]] bool OnchainOfferReviewable(
		not_null<const HistoryItem*> item,
		TimeId now) {
	const auto offer = item->Get<HistoryServiceGiftOnchainOffer>();
	return offer && GiftOnchainOfferReviewable(offer, now);
}

} // namespace

ThemeDocument::ThemeDocument(
	not_null<Element*> parent,
	DocumentData *document)
: ThemeDocument(parent, document, std::nullopt, 0) {
}

ThemeDocument::ThemeDocument(
	not_null<Element*> parent,
	DocumentData *document,
	const std::optional<Data::WallPaper> &params,
	int serviceWidth)
: File(parent, parent->data())
, _data(document)
, _serviceWidth(serviceWidth) {
	Expects(params.has_value()
		|| (_data && (_data->hasThumbnail() || _data->isTheme())));

	if (params) {
		_background = params->backgroundColors();
		_patternOpacity = params->patternOpacity();
		_gradientRotation = params->gradientRotation();
		_blurredWallPaper = params->isBlurred();
		_dimmingIntensity = (!params->document()
			|| params->isPattern()
			|| !_serviceWidth)
			? 0
			: std::max(params->patternIntensity(), 0);
	}
	const auto fullId = _parent->data()->fullId();
	if (_data) {
		_data->loadThumbnail(fullId);
		setDocumentLinks(_data, parent->data());
		setStatusSize(Ui::FileStatusSizeReady, _data->size, -1, 0);
	} else {
		class EmptyFileClickHandler final : public FileClickHandler {
		public:
			using FileClickHandler::FileClickHandler;

		private:
			void onClickImpl() const override {
			}

		};

		// We could open BackgroundPreviewBox here, but right now
		// WebPage that created ThemeDocument as its attachment does it.
		//
		// So just provide a non-null click handler for this hack to work.
		setLinks(
			std::make_shared<EmptyFileClickHandler>(fullId),
			nullptr,
			nullptr);
	}
}

ThemeDocument::~ThemeDocument() {
	if (_dataMedia) {
		_data->owner().keepAlive(base::take(_dataMedia));
		_parent->checkHeavyPart();
	}
}

std::optional<Data::WallPaper> ThemeDocument::ParamsFromUrl(
		const QString &url) {
	const auto local = Core::TryConvertUrlToLocal(url);
	const auto paramsPosition = local.indexOf('?');
	if (paramsPosition < 0) {
		return std::nullopt;
	}
	const auto paramsString = local.mid(paramsPosition + 1);
	const auto params = qthelp::url_parse_params(
		paramsString,
		qthelp::UrlParamNameTransform::ToLower);
	auto paper = Data::DefaultWallPaper().withUrlParams(params);
	return paper.backgroundColors().empty()
		? std::nullopt
		: std::make_optional(std::move(paper));
}

QSize ThemeDocument::countOptimalSize() {
	if (_serviceWidth > 0) {
		return { _serviceWidth, _serviceWidth };
	}

	if (!_data) {
		return { st::maxWallPaperWidth, st::maxWallPaperHeight };
	} else if (_data->isTheme()) {
		return st::historyThemeSize;
	}
	const auto &location = _data->thumbnailLocation();
	auto tw = style::ConvertScale(location.width());
	auto th = style::ConvertScale(location.height());
	if (!tw || !th) {
		tw = th = 1;
	}
	th = (st::maxWallPaperWidth * th) / tw;
	tw = st::maxWallPaperWidth;

	const auto maxWidth = tw;
	const auto minHeight = std::clamp(
		th,
		st::minPhotoSize,
		st::maxWallPaperHeight);
	return { maxWidth, minHeight };
}

QSize ThemeDocument::countCurrentSize(int newWidth) {
	if (_serviceWidth) {
		_pixw = _pixh = _serviceWidth;
		return { _serviceWidth, _serviceWidth };
	}
	if (!_data) {
		_pixw = st::maxWallPaperWidth;
		_pixh = st::maxWallPaperHeight;
		return { _pixw, _pixh };
	} else if (_data->isTheme()) {
		_pixw = st::historyThemeSize.width();
		_pixh = st::historyThemeSize.height();
		return st::historyThemeSize;
	}
	const auto &location = _data->thumbnailLocation();
	auto tw = style::ConvertScale(location.width());
	auto th = style::ConvertScale(location.height());
	if (!tw || !th) {
		tw = th = 1;
	}

	// We use pix() for image copies, because we rely that backgrounds
	// are always displayed with the same dimensions (not pixSingle()).
	_pixw = maxWidth();// std::min(newWidth, maxWidth());
	_pixh = minHeight();// (_pixw * th / tw);

	newWidth = _pixw;
	const auto newHeight = _pixh; /*std::clamp(
		_pixh,
		st::minPhotoSize,
		st::maxWallPaperHeight);*/
	return { newWidth, newHeight };
}

void ThemeDocument::draw(QPainter &p, const PaintContext &context) const {
	if (width() < st::msgPadding.left() + st::msgPadding.right() + 1) return;

	ensureDataMediaCreated();

	if (_data) {
		_dataMedia->automaticLoad(_realParent->fullId(), _parent->data());
	}
	const auto st = context.st;
	const auto sti = context.imageStyle();
	auto loaded = dataLoaded();
	auto displayLoading = _data && _data->displayLoading();

	auto paintx = 0, painty = 0, paintw = width(), painth = height();

	if (displayLoading) {
		ensureAnimation();
		if (!_animation->radial.animating()) {
			_animation->radial.start(dataProgress());
		}
	}
	const auto radial = isRadialAnimation();

	auto rthumb = style::rtlrect(paintx, painty, paintw, painth, width());
	validateThumbnail();
	p.drawPixmap(rthumb.topLeft(), _thumbnail);
	if (context.selected()) {
		Ui::FillComplexOverlayRect(
			p,
			rthumb,
			st->msgSelectOverlay(),
			st->msgSelectOverlayCorners(Ui::CachedCornerRadius::Small));
	}

	if (_data) {
		if (!_serviceWidth) {
			auto statusX = paintx + st::msgDateImgDelta + st::msgDateImgPadding.x();
			auto statusY = painty + st::msgDateImgDelta + st::msgDateImgPadding.y();
			auto statusW = st::normalFont->width(_statusText) + 2 * st::msgDateImgPadding.x();
			auto statusH = st::normalFont->height + 2 * st::msgDateImgPadding.y();
			Ui::FillRoundRect(p, style::rtlrect(statusX - st::msgDateImgPadding.x(), statusY - st::msgDateImgPadding.y(), statusW, statusH, width()), sti->msgDateImgBg, sti->msgDateImgBgCorners);
			p.setFont(st::normalFont);
			p.setPen(st->msgDateImgFg());
			Ui::DrawTextLeft(
				p,
				statusX,
				statusY,
				width(),
				_statusText,
				statusW - 2 * st::msgDateImgPadding.x());
		}
		if ((radial || (!loaded && !_data->loading()))
			&& (_parent->context() != Context::MediaEditor)) {
			const auto radialOpacity = (radial && loaded && !_data->uploading())
				? _animation->radial.opacity() :
				1.;
			const auto innerSize = st::msgFileLayout.thumbSize;
			QRect inner(rthumb.x() + (rthumb.width() - innerSize) / 2, rthumb.y() + (rthumb.height() - innerSize) / 2, innerSize, innerSize);
			p.setPen(Qt::NoPen);
			if (context.selected()) {
				p.setBrush(st->msgDateImgBgSelected());
			} else if (isThumbAnimation()) {
				auto over = _animation->a_thumbOver.value(1.);
				p.setBrush(anim::brush(st->msgDateImgBg(), st->msgDateImgBgOver(), over));
			} else {
				auto over = ClickHandler::showAsActive(_data->loading() ? _cancell : _openl);
				p.setBrush(over ? st->msgDateImgBgOver() : st->msgDateImgBg());
			}

			p.setOpacity(radialOpacity * p.opacity());

			{
				auto hq = PainterHighQualityEnabler(p);
				p.drawEllipse(inner);
			}

			p.setOpacity(radialOpacity);
			const auto &icon = (radial || _data->loading())
				? sti->historyFileThumbCancel
				: sti->historyFileThumbDownload;
			icon.paintInCenter(p, inner);
			p.setOpacity(1);
			if (radial) {
				QRect rinner(inner.marginsRemoved(QMargins(st::msgFileRadialLine, st::msgFileRadialLine, st::msgFileRadialLine, st::msgFileRadialLine)));
				_animation->radial.draw(p, rinner, st::msgFileRadialLine, sti->historyFileThumbRadialFg);
			}
		}
	}
}

void ThemeDocument::ensureDataMediaCreated() const {
	if (_dataMedia || !_data) {
		return;
	}
	_dataMedia = _data->createMediaView();
	if (checkGoodThumbnail()) {
		_dataMedia->goodThumbnailWanted();
	}
	_dataMedia->thumbnailWanted(_realParent->fullId());
	_parent->history()->owner().registerHeavyViewPart(_parent);
}

bool ThemeDocument::checkGoodThumbnail() const {
	return _data && (!_data->hasThumbnail() || !_data->isPatternWallPaper());
}

void ThemeDocument::validateThumbnail() const {
	const auto isDark = Window::Theme::IsNightMode();
	if (_isDark != isDark) {
		_isDark = isDark;
		_thumbnailGood = -1;
	}
	if (checkGoodThumbnail()) {
		if (_thumbnailGood > 0) {
			return;
		}
		ensureDataMediaCreated();
		if (const auto good = _dataMedia->goodThumbnail()) {
			prepareThumbnailFrom(good, 1);
			return;
		}
	}
	if (_thumbnailGood >= 0) {
		return;
	}
	if (!_data) {
		generateThumbnail();
		return;
	}
	ensureDataMediaCreated();
	if (const auto normal = _dataMedia->thumbnail()) {
		prepareThumbnailFrom(normal, 0);
	} else if (_thumbnail.isNull()) {
		if (const auto blurred = _dataMedia->thumbnailInline()) {
			prepareThumbnailFrom(blurred, -1);
		}
	}
}

QImage ThemeDocument::finishServiceThumbnail(QImage image) const {
	if (!_serviceWidth) {
		return image;
	} else if (_isDark && _dimmingIntensity > 0) {
		image.setDevicePixelRatio(style::DevicePixelRatio());
		auto p = QPainter(&image);
		const auto alpha = 255 * _dimmingIntensity / 100;
		p.fillRect(0, 0, _pixw, _pixh, QColor(0, 0, 0, alpha));
	}
	if (_blurredWallPaper) {
		constexpr auto kRadius = 16;
		image = Images::BlurLargeImage(std::move(image), kRadius);
	}
	return Images::Circle(std::move(image));
}

void ThemeDocument::generateThumbnail() const {
	auto image = Ui::GenerateBackgroundImage(
		QSize(_pixw, _pixh) * style::DevicePixelRatio(),
		_background,
		_gradientRotation,
		_patternOpacity);
	_thumbnail = Ui::PixmapFromImage(
		finishServiceThumbnail(std::move(image)));
	_thumbnail.setDevicePixelRatio(style::DevicePixelRatio());
	_thumbnailGood = 1;
}

void ThemeDocument::prepareThumbnailFrom(
		not_null<Image*> image,
		int good) const {
	Expects(_data != nullptr);
	Expects(_thumbnailGood <= good);

	const auto isTheme = _data->isTheme();
	const auto isPattern = _data->isPatternWallPaper();
	auto options = (good >= 0 ? Images::Option(0) : Images::Option::Blur)
		| (isPattern
			? Images::Option::TransparentBackground
			: Images::Option(0));
	auto original = image->original();
	const auto &location = _data->thumbnailLocation();
	auto tw = isTheme ? _pixw : style::ConvertScale(location.width());
	auto th = isTheme ? _pixh : style::ConvertScale(location.height());
	if (!tw || !th) {
		tw = th = 1;
	}
	const auto ratio = style::DevicePixelRatio();
	const auto resizeTo = _serviceWidth
		? QSize(tw, th).scaled(_pixw, _pixh, Qt::KeepAspectRatioByExpanding)
		: QSize(_pixw, (_pixw * th) / tw);
	original = Images::Prepare(
		std::move(original),
		resizeTo * ratio,
		{ .options = options, .outer = { _pixw, _pixh } });
	if (isPattern) {
		original = Ui::PreparePatternImage(
			std::move(original),
			_background,
			_gradientRotation,
			_patternOpacity);
		original.setDevicePixelRatio(ratio);
	}
	_thumbnail = Ui::PixmapFromImage(
		finishServiceThumbnail(std::move(original)));
	_thumbnailGood = good;
}

TextState ThemeDocument::textState(QPoint point, StateRequest request) const {
	auto result = TextState(_parent);

	if (width() < st::msgPadding.left() + st::msgPadding.right() + 1) {
		return result;
	}
	auto paintx = 0, painty = 0, paintw = width(), painth = height();
	if (QRect(paintx, painty, paintw, painth).contains(point)) {
		if (!_data) {
			result.link = _openl;
		} else if (_data->uploading()) {
			result.link = _cancell;
		} else if (dataLoaded()) {
			result.link = _openl;
		} else if (_data->loading()) {
			result.link = _cancell;
		} else {
			result.link = _openl;
		}
	}
	return result;
}

float64 ThemeDocument::dataProgress() const {
	ensureDataMediaCreated();
	return _data ? _dataMedia->progress() : 1.;
}

bool ThemeDocument::dataFinished() const {
	return !_data
		|| (!_data->loading()
			&& (!_data->uploading() || _data->waitingForAlbum()));
}

bool ThemeDocument::dataLoaded() const {
	ensureDataMediaCreated();
	return !_data || _dataMedia->loaded();
}

bool ThemeDocument::isReadyForOpen() const {
	ensureDataMediaCreated();
	return !_data || _dataMedia->loaded();
}

bool ThemeDocument::hasHeavyPart() const {
	return (_dataMedia != nullptr);
}

void ThemeDocument::unloadHeavyPart() {
	_dataMedia = nullptr;
}

ThemeDocumentBox::ThemeDocumentBox(
	not_null<Element*> parent,
	const Data::WallPaper &paper)
: _parent(parent)
, _emojiId(paper.emojiId()) {
	Window::WallPaperResolved(
		&_parent->history()->owner(),
		&paper
	) | rpl::on_next([=](const Data::WallPaper *paper) {
		_parent->repaint();
		if (!paper) {
			_preview.reset();
		} else {
			createPreview(*paper);
		}
	}, _lifetime);
}

void ThemeDocumentBox::createPreview(const Data::WallPaper &paper) {
	_preview.emplace(
		_parent,
		paper.document(),
		paper,
		st::msgServicePhotoWidth);
	_preview->initDimensions();
	_preview->resizeGetHeight(_preview->maxWidth());
}

ThemeDocumentBox::~ThemeDocumentBox() = default;

int ThemeDocumentBox::top() {
	return st::msgServiceGiftBoxButtonMargins.top();
}

QSize ThemeDocumentBox::size() {
	return _preview
		? QSize(_preview->maxWidth(), _preview->minHeight())
		: QSize(st::msgServicePhotoWidth, st::msgServicePhotoWidth);
}

TextWithEntities ThemeDocumentBox::title() {
	return {};
}

TextWithEntities ThemeDocumentBox::subtitle() {
	return _parent->data()->notificationText();
}

rpl::producer<QString> ThemeDocumentBox::button() {
	if (_parent->data()->out() || _parent->history()->peer->isChannel()) {
		return {};
	}
	return rpl::conditional(
		WallPaperRevertableValue(_parent->data()),
		tr::lng_action_set_wallpaper_remove(),
		tr::lng_action_set_wallpaper_button());
}

ClickHandlerPtr ThemeDocumentBox::createViewLink() {
	const auto to = _parent->history()->peer;
	if (to->isChannel()) {
		return nullptr;
	}
	const auto out = _parent->data()->out();
	const auto media = _parent->data()->media();
	const auto weak = base::make_weak(_parent);
	const auto paper = media ? media->paper() : nullptr;
	const auto maybe = paper ? *paper : std::optional<Data::WallPaper>();
	const auto itemId = _parent->data()->fullId();
	return std::make_shared<LambdaClickHandler>([=](ClickContext context) {
		const auto my = context.other.value<ClickHandlerContext>();
		if (const auto controller = my.sessionWindow.get()) {
			const auto view = weak.get();
			if (view
				&& !view->data()->out()
				&& WallPaperRevertable(view->data())) {
				const auto reset = crl::guard(weak, [=](Fn<void()> close) {
					const auto api = &controller->session().api();
					api->request(MTPmessages_SetChatWallPaper(
						MTP_flags(MTPmessages_SetChatWallPaper::Flag::f_revert),
						view->data()->history()->peer->input(),
						MTPInputWallPaper(),
						MTPWallPaperSettings(),
						MTPint()
					)).done([=](const MTPUpdates &result) {
						api->applyUpdates(result);
					}).send();
					close();
				});
				controller->show(Ui::MakeConfirmBox({
					.text = tr::lng_background_sure_reset_default(),
					.confirmed = reset,
					.confirmText = tr::lng_background_reset_default(),
				}));
			} else if (out) {
				controller->toggleChooseChatTheme(to);
			} else if (maybe) {
				controller->show(Box<BackgroundPreviewBox>(
					controller,
					*maybe,
					BackgroundPreviewArgs{ to, itemId }));
			}
		}
	});
}

void ThemeDocumentBox::draw(
		QPainter &p,
		const PaintContext &context,
		const QRect &geometry) {
	if (_preview) {
		p.translate(geometry.topLeft());
		_preview->draw(p, context);
		p.translate(-geometry.topLeft());
	}
}

void ThemeDocumentBox::stickerClearLoopPlayed() {
}

std::unique_ptr<StickerPlayer> ThemeDocumentBox::stickerTakePlayer(
		not_null<DocumentData*> data,
		const Lottie::ColorReplacements *replacements) {
	return nullptr;
}

bool ThemeDocumentBox::hasHeavyPart() {
	return _preview && _preview->hasHeavyPart();
}

void ThemeDocumentBox::unloadHeavyPart() {
	if (_preview) {
		_preview->unloadHeavyPart();
	}
}

GiftServiceBox::GiftServiceBox(
	not_null<Element*> parent,
	not_null<Data::MediaGiftBox*> gift)
: _parent(parent)
, _data(*gift->gift())
, _review((_data.type == Data::GiftType::OnchainOffer)
	&& OnchainOfferReviewable(parent->data(), base::unixtime::now()))
, _withdraw((_data.type == Data::GiftType::OnchainOffer)
	&& CanWithdrawGiftOnchainOffer(
		parent->data(),
		base::unixtime::now())) {
}

GiftServiceBox::~GiftServiceBox() = default;

int GiftServiceBox::top() {
	return st::msgServiceStarGiftStickerTop;
}

int GiftServiceBox::width() {
	return st::msgServiceStarGiftBoxWidth;
}

QSize GiftServiceBox::size() {
	return QSize(
		st::msgServiceGiftThemeStickerSize,
		st::msgServiceGiftThemeStickerSize).grownBy(
			st::msgServiceGiftThemeStickerPadding);
}

TextWithEntities GiftServiceBox::title() {
	return {};
}

TextWithEntities GiftServiceBox::subtitle() {
	if (_data.type == Data::GiftType::OnchainOffer) {
		const auto item = _parent->data();
		const auto offer = item->Get<HistoryServiceGiftOnchainOffer>();
		const auto now = base::unixtime::now();
		_shownLeft = offer ? GiftOnchainOfferTimeLeft(offer, now) : 0;
		if ((_review && !OnchainOfferReviewable(item, now))
			|| (_withdraw && !CanWithdrawGiftOnchainOffer(item, now))) {
			removeButton();
		}
		return GiftOnchainOfferCardText(item, now);
	}
	const auto giftName = tr::bold(Data::UniqueGiftName(*_data.unique));
	if (_data.type == Data::GiftType::GiftOffer) {
		const auto item = _parent->data();
		if (const auto suggestion = item->Get<HistoryMessageSuggestion>()) {
			const auto amount = suggestion->price;
			const auto cost = tr::bold(PrepareCreditsAmountText(amount));
			auto text = tr::marked();
			if (_parent->data()->out()) {
				text.append(tr::lng_action_gift_offer_you(
					tr::now,
					lt_cost,
					cost,
					lt_name,
					giftName,
					tr::marked));
			} else {
				text.append(tr::lng_action_gift_offer_incoming(
					tr::now,
					lt_amount,
					cost,
					tr::marked));
			}
			text.append(u"\n\n"_q);

			const auto ends = suggestion->date;
			const auto now = base::unixtime::now();
			const auto expired = (now >= ends);

			checkKeyboardRemoval(suggestion, expired);

			if (suggestion->accepted) {
				text.append(
					tr::lng_action_gift_offer_state_accepted(tr::now));
			} else if (suggestion->rejected) {
				text.append(
					tr::lng_action_gift_offer_state_rejected(tr::now));
			} else {
				if (expired) {
					text.append(
						tr::lng_action_gift_offer_state_expired(tr::now));
				} else {
					auto time = QString();
					const auto left = (ends - now) + 59;
					if (left >= 3600) {
						const auto hours = left / 3600;
						const auto minutes = (left % 3600) / 60;
						time = minutes
							? tr::lng_action_gift_offer_time_medium(
								tr::now,
								lt_hours,
								QString::number(hours),
								lt_minutes,
								QString::number(minutes))
							: tr::lng_action_gift_offer_time_large(
								tr::now,
								lt_hours,
								QString::number(hours));
					} else {
						const auto minutes = left / 60;
						time = tr::lng_action_gift_offer_time_small(
							tr::now,
							lt_minutes,
							QString::number(minutes));
					}
					text.append(tr::lng_action_gift_offer_state_expires(
						tr::now,
						lt_time,
						tr::bold(time),
						tr::marked));

					const auto tillNext = left % 60;
					_changeTimer.setCallback([=] { _changes.fire({}); });
					_changeTimer.callOnce((tillNext ? tillNext : 60)
						* crl::time(1000));
				}
			}
			return text;
		}
	} else if (_parent->data()->out()) {
		return tr::lng_action_you_gift_theme_changed(
			tr::now,
			lt_name,
			giftName,
			tr::marked);
	} else {
		return tr::lng_action_gift_theme_changed(
			tr::now,
			lt_from,
			tr::bold(_parent->data()->from()->shortName()),
			lt_name,
			giftName,
			tr::marked);
	}
	return _parent->data()->originalText();
}

void GiftServiceBox::checkKeyboardRemoval(
		not_null<const HistoryMessageSuggestion*> suggestion,
		bool expired) {
	Expects(_data.type == Data::GiftType::GiftOffer);

	const auto item = _parent->data();
	if (const auto markup = item->Get<HistoryMessageReplyMarkup>()) {
		if (!markup->data.isTrivial()) {
			if (suggestion->accepted || suggestion->rejected || expired) {
				crl::on_main(this, [=] {
					clearKeyboard();
				});
			}
		}
	}
}

void GiftServiceBox::clearKeyboard() {
	Expects(_data.type == Data::GiftType::GiftOffer);

	const auto item = _parent->data();
	if (const auto markup = item->Get<HistoryMessageReplyMarkup>()) {
		markup->updateSuggestControls(SuggestionActions::None);
		item->history()->owner().requestItemResize(item);
	}
}

rpl::producer<> GiftServiceBox::changes() {
	if (_data.type != Data::GiftType::GiftOffer
		&& _data.type != Data::GiftType::OnchainOffer) {
		return nullptr;
	}
	return _changes.events();
}

rpl::producer<QString> GiftServiceBox::button() {
	if (_review) {
		return tr::lng_action_gift_onchain_offer_review();
	} else if (_withdraw) {
		return tr::lng_gift_onchain_offer_withdraw();
	} else if (_data.type == Data::GiftType::GiftOffer
		|| _data.type == Data::GiftType::OnchainOffer) {
		return nullptr;
	}
	return tr::lng_sticker_premium_view();
}

ClickHandlerPtr GiftServiceBox::createViewLink() {
	return std::make_shared<UrlClickHandler>(
		u"tg://nft?slug="_q + _data.unique->slug);
}

ClickHandlerPtr GiftServiceBox::createButtonLink() {
	const auto item = _parent->data();
	const auto itemId = item->fullId();
	if (_withdraw) {
		const auto session = &item->history()->session();
		return std::make_shared<LambdaClickHandler>([=](ClickContext context) {
			const auto my = context.other.value<ClickHandlerContext>();
			const auto controller = my.sessionWindow.get();
			if (controller && (&controller->session() == session)) {
				Ui::WithdrawOnchainGiftOffer(controller->uiShow(), itemId);
			}
		});
	} else if (!_review) {
		const auto offer = item->Get<HistoryServiceGiftOnchainOffer>();
		if (offer && offer->originalOfferLink) {
			return offer->originalOfferLink;
		}
		return createViewLink();
	}
	return std::make_shared<LambdaClickHandler>([=](ClickContext context) {
		const auto my = context.other.value<ClickHandlerContext>();
		if (const auto controller = my.sessionWindow.get()) {
			ShowGiftOnchainOfferReview(controller, itemId);
		}
	});
}

int GiftServiceBox::buttonSkip() {
	return st::msgServiceGiftBoxButtonMargins.top();
}

std::optional<Ui::Premium::MiniStarsType> GiftServiceBox::buttonMinistars() {
	if (!_review) {
		return std::nullopt;
	}
	return Ui::Premium::MiniStarsType::SlowDiamondStars;
}

void GiftServiceBox::cacheUniqueBackground(int width, int height) {
	if (!_patternEmoji) {
		const auto session = &_parent->data()->history()->session();
		_patternEmoji = session->data().customEmojiManager().create(
			_data.unique->pattern.document,
			[=] { _parent->repaint(); },
			Data::CustomEmojiSizeTag::Large);
		[[maybe_unused]] const auto preload = _patternEmoji->ready();
	}
	const auto inner = QRect(0, 0, width, height);
	const auto ratio = style::DevicePixelRatio();
	if (_backgroundCache.size() != inner.size() * ratio) {
		_backgroundCache = QImage(
			inner.size() * ratio,
			QImage::Format_ARGB32_Premultiplied);
		_backgroundCache.fill(Qt::transparent);
		_backgroundCache.setDevicePixelRatio(ratio);

		const auto radius = st::giftBoxGiftRadius;
		auto p = QPainter(&_backgroundCache);
		auto hq = PainterHighQualityEnabler(p);
		auto gradient = QRadialGradient(inner.center(), inner.width() / 2);
		gradient.setStops({
			{ 0., _data.unique->backdrop.centerColor },
			{ 1., _data.unique->backdrop.edgeColor },
		});
		p.setBrush(gradient);
		p.setPen(Qt::NoPen);
		p.drawRoundedRect(inner, radius, radius);
		_backroundPatterned = false;
	}
	if (!_backroundPatterned && _patternEmoji->ready()) {
		_backroundPatterned = true;
		auto p = QPainter(&_backgroundCache);
		p.setClipRect(inner);
		const auto skip = inner.width() / 3;
		Ui::PaintBgPoints(
			p,
			Ui::PatternBgPointsSmall(),
			_patternCache,
			_patternEmoji.get(),
			*_data.unique,
			QRect(-skip, 0, inner.width() + 2 * skip, inner.height()));
	}
}

void GiftServiceBox::draw(
		QPainter &p,
		const PaintContext &context,
		const QRect &geometry) {
	cacheUniqueBackground(geometry.width(), geometry.height());
	p.drawImage(geometry.topLeft(), _backgroundCache);

	if (_sticker) {
		_sticker->draw(
			p,
			context,
			geometry.marginsRemoved(st::msgServiceGiftThemeStickerPadding));
	} else {
		ensureStickerCreated();
	}
	if (_data.type == Data::GiftType::OnchainOffer) {
		paintOnchainOfferRibbon(p, geometry);
		armOnchainOfferTick();
	}
}

void GiftServiceBox::paintOnchainOfferRibbon(
		QPainter &p,
		const QRect &geometry) {
	const auto offer = _parent->data()->Get<HistoryServiceGiftOnchainOffer>();
	if (!offer) {
		return;
	}
	const auto badge = OnchainOfferRibbon(*_data.unique, offer);
	if (_ribbonCache.isNull() || _ribbonText != badge.text) {
		_ribbonText = badge.text;
		_ribbonCache = Info::PeerGifts::ValidateRotatedBadge(
			badge,
			QMargins());
	}
	const auto overhang = st::lineWidth;
	const auto ratio = _ribbonCache.devicePixelRatio();
	const auto ribbonWidth = _ribbonCache.width() / ratio;
	p.save();
	p.setClipRect(
		geometry.marginsAdded({ overhang, overhang, overhang, overhang }),
		Qt::IntersectClip);
	p.drawImage(
		QPointF(
			geometry.x() + geometry.width() + overhang - ribbonWidth,
			geometry.y() - overhang),
		_ribbonCache);
	p.restore();
}

void GiftServiceBox::armOnchainOfferTick() {
	if (!_shownLeft || _changeTimer.isActive()) {
		return;
	}
	constexpr auto kSecond = crl::time(1000);
	constexpr auto kNewSecondMargin = crl::time(5);
	// Sample the phase first, so a second ending in between reads as stale.
	const auto phase = QDateTime::currentMSecsSinceEpoch() % kSecond;
	const auto offer = _parent->data()->Get<HistoryServiceGiftOnchainOffer>();
	const auto left = offer
		? GiftOnchainOfferTimeLeft(offer, base::unixtime::now())
		: TimeId();
	_changeTimer.setCallback([=] { _changes.fire({}); });
	_changeTimer.callOnce(
		((left == _shownLeft) ? (kSecond - phase + kNewSecondMargin) : 0),
		Qt::PreciseTimer);
}

void GiftServiceBox::removeButton() {
	_review = false;
	_withdraw = false;
	crl::on_main(this, [=] {
		const auto item = _parent->data();
		item->history()->owner().requestItemViewRefresh(item);
	});
}

bool GiftServiceBox::hideServiceText() {
	return true;
}

void GiftServiceBox::stickerClearLoopPlayed() {
	if (_sticker) {
		_sticker->stickerClearLoopPlayed();
	}
}

std::unique_ptr<StickerPlayer> GiftServiceBox::stickerTakePlayer(
		not_null<DocumentData*> data,
		const Lottie::ColorReplacements *replacements) {
	return _sticker
		? _sticker->stickerTakePlayer(data, replacements)
		: nullptr;
}

bool GiftServiceBox::hasHeavyPart() {
	return (_sticker ? _sticker->hasHeavyPart() : false);
}

void GiftServiceBox::unloadHeavyPart() {
	if (_sticker) {
		_sticker->unloadHeavyPart();
	}
}

void GiftServiceBox::ensureStickerCreated() const {
	if (_sticker) {
		return;
	}
	const auto document = _data.unique->model.document;
	const auto sticker = document->sticker();
	Assert(sticker != nullptr);
	_sticker.emplace(_parent, document, false, _parent);
	_sticker->setPlayingOnce(true);
	_sticker->initSize(st::msgServiceGiftThemeStickerSize);
	_parent->repaint();
}

} // namespace HistoryView
