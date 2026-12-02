/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/media/history_view_unique_gift.h"

#include "base/unixtime.h"
#include "boxes/star_gift_box.h"
#include "chat_helpers/stickers_lottie.h"
#include "core/click_handler_types.h"
#include "core/ui_integration.h"
#include "data/stickers/data_custom_emoji.h"
#include "data/data_birthday.h"
#include "data/data_session.h"
#include "data/data_star_gift.h"
#include "data/data_web_page.h"
#include "history/view/media/history_view_media_generic.h"
#include "history/view/media/history_view_premium_gift.h"
#include "history/view/history_view_cursor_state.h"
#include "history/view/history_view_element.h"
#include "history/view/history_view_text_helper.h"
#include "history/history.h"
#include "history/history_item.h"
#include "info/peer_gifts/info_peer_gifts_common.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "settings/settings_credits_graphics.h"
#include "ui/chat/chat_style.h"
#include "ui/effects/ministar_particles.h"
#include "ui/effects/premium_stars_colored.h"
#include "ui/effects/ripple_animation.h"
#include "ui/effects/unique_gift_message_bubble.h"
#include "ui/layers/generic_box.h"
#include "ui/text/text_utilities.h"
#include "ui/dynamic_image.h"
#include "ui/dynamic_thumbnails.h"
#include "ui/painter.h"
#include "ui/power_saving.h"
#include "ui/rect.h"
#include "ui/top_background_gradient.h"
#include "window/window_session_controller.h"

#include "styles/style_chat.h"
#include "styles/style_credits.h"
#include "styles/style_polls.h"

namespace HistoryView {
namespace {

class ButtonPart final : public MediaGenericPart {
public:
	ButtonPart(
		const QString &text,
		QMargins margins,
		Fn<void()> repaint,
		ClickHandlerPtr link,
		QColor bg = QColor(0, 0, 0, 0));

	void draw(
		QPainter &p,
		not_null<const MediaGeneric*> owner,
		const PaintContext &context,
		int outerWidth) const override;
	TextState textState(
		QPoint point,
		StateRequest request,
		int outerWidth) const override;

	void clickHandlerPressedChanged(
		const ClickHandlerPtr &p,
		bool pressed) override;

	QSize countOptimalSize() override;
	QSize countCurrentSize(int newWidth) override;

private:
	Ui::Text::String _text;
	QMargins _margins;
	QColor _bg;
	QSize _size;

	ClickHandlerPtr _link;
	std::unique_ptr<Ui::RippleAnimation> _ripple;
	mutable Ui::Premium::ColoredMiniStars _stars;
	mutable std::optional<QColor> _starsLastColor;
	Fn<void()> _repaint;

	mutable QPoint _lastPoint;

};

class TextBubblePart final : public MediaGenericTextPart {
public:
	TextBubblePart(
		TextWithEntities text,
		QMargins margins,
		Data::UniqueGiftBackdrop backdrop,
		ClickHandlerPtr link);

	void draw(
		QPainter &p,
		not_null<const MediaGeneric*> owner,
		const PaintContext &context,
		int outerWidth) const override;
	TextState textState(
		QPoint point,
		StateRequest request,
		int outerWidth) const override;

private:
	void setupPen(
		QPainter &p,
		not_null<const MediaGeneric*> owner,
		const PaintContext &context) const override;
	int elisionLines() const override;

	Data::UniqueGiftBackdrop _backdrop;
	ClickHandlerPtr _link;

};

class UniqueGiftMessagePart final : public MediaGenericPart {
public:
	UniqueGiftMessagePart(
		not_null<Element*> parent,
		const TextWithEntities &text,
		const QString &placeholder,
		std::shared_ptr<Ui::DynamicImage> image);

	void draw(
		QPainter &p,
		not_null<const MediaGeneric*> owner,
		const PaintContext &context,
		int outerWidth) const override;
	TextState textState(
		QPoint point,
		StateRequest request,
		int outerWidth) const override;

	bool hasHeavyPart() override;
	void unloadHeavyPart() override;

	QSize countOptimalSize() override;
	QSize countCurrentSize(int newWidth) override;

private:
	[[nodiscard]] int resolveLayout(int outerWidth);

	const not_null<Element*> _parent;
	Ui::Text::String _text;
	const std::shared_ptr<Ui::DynamicImage> _image;
	Ui::UniqueGiftMessageBubble::Layout _layout;
	bool _placeholder = false;
	mutable bool _subscribed = false;

};

TextBubblePart::TextBubblePart(
	TextWithEntities text,
	QMargins margins,
	Data::UniqueGiftBackdrop backdrop,
	ClickHandlerPtr link)
: MediaGenericTextPart(
	std::move(text),
	margins,
	st::uniqueGiftReleasedBy.style,
	{},
	{},
	style::al_top)
, _backdrop(backdrop)
, _link(std::move(link)) {
}

void TextBubblePart::draw(
		QPainter &p,
		not_null<const MediaGeneric*> owner,
		const PaintContext &context,
		int outerWidth) const {
	auto hq = PainterHighQualityEnabler(p);
	p.setPen(Qt::NoPen);
	p.setOpacity(0.5);
	p.setBrush(_backdrop.patternColor);
	const auto radius = height() / 2.;
	const auto left = (outerWidth - width()) / 2;
	const auto r = QRect(left, 0, width(), height());
	p.drawRoundedRect(r, radius, radius);
	p.setOpacity(1.);

	MediaGenericTextPart::draw(p, owner, context, outerWidth);
}

TextState TextBubblePart::textState(
		QPoint point,
		StateRequest request,
		int outerWidth) const {
	auto result = TextState();
	const auto left = (outerWidth - width()) / 2;
	if (point.x() >= left
		&& point.y() >= 0
		&& point.x() < left + width()
		&& point.y() < height()) {
		result.link = _link;
	}
	return result;
}

void TextBubblePart::setupPen(
		QPainter &p,
		not_null<const MediaGeneric*> owner,
		const PaintContext &context) const {
	p.setPen(_backdrop.textColor);
}

int TextBubblePart::elisionLines() const {
	return 1;
}

UniqueGiftMessagePart::UniqueGiftMessagePart(
	not_null<Element*> parent,
	const TextWithEntities &text,
	const QString &placeholder,
	std::shared_ptr<Ui::DynamicImage> image)
: _parent(parent)
, _text(
	st::chatUniqueTextStyle,
	(text.empty() ? tr::marked(placeholder) : text),
	kMarkupTextOptions,
	0,
	Core::TextContext({
		.session = &parent->history()->session(),
		.repaint = [parent] { parent->customEmojiRepaint(); },
	}))
, _image(std::move(image))
, _placeholder(text.empty()) {
	InitElementTextPart(parent, _text);
}

void UniqueGiftMessagePart::draw(
		QPainter &p,
		not_null<const MediaGeneric*> owner,
		const PaintContext &context,
		int outerWidth) const {
	Ui::UniqueGiftMessageBubble::Paint(
		p,
		st::chatUniqueMessageBubble,
		_layout);
	if (!_subscribed) {
		_subscribed = true;
		const auto raw = _parent;
		_image->subscribeToUpdates([raw] { raw->repaint(); });
		raw->history()->owner().registerHeavyViewPart(raw);
	}
	p.drawImage(
		_layout.avatar.topLeft(),
		_image->image(st::chatUniqueMessageBubble.avatarSize));

	auto textColor = QColor(Qt::white);
	if (_placeholder) {
		textColor.setAlphaF(st::uniqueGiftMessagePlaceholderOpacity);
	}
	p.setPen(textColor);
	_parent->prepareCustomEmojiPaint(_text);
	_text.draw(p, {
		.position = _layout.text.topLeft(),
		.outerWidth = outerWidth,
		.availableWidth = _layout.text.width(),
		.align = style::al_topleft,
		.palette = &context.st->serviceTextPalette(),
		.pre = context.messageStyle()->preCache.get(),
		.blockquote = context.quoteCache(
			_parent->contentColorCollectible(),
			_parent->contentColorIndex()),
		.spoiler = Ui::Text::DefaultSpoilerCache(),
		.now = context.now,
		.pausedEmoji = context.paused || On(PowerSaving::kEmojiChat),
		.pausedSpoiler = context.paused || On(PowerSaving::kChatSpoiler),
		.selection = context.selection,
		.elisionLines = 0,
	});
}

TextState UniqueGiftMessagePart::textState(
		QPoint point,
		StateRequest request,
		int outerWidth) const {
	point -= _layout.text.topLeft();
	auto forText = request.forText();
	forText.align = style::al_topleft;
	return TextState(
		nullptr,
		_text.getState(point, _layout.text.width(), forText));
}

bool UniqueGiftMessagePart::hasHeavyPart() {
	return _subscribed;
}

void UniqueGiftMessagePart::unloadHeavyPart() {
	_text.unloadPersistentAnimation();
	if (_subscribed) {
		_subscribed = false;
		_image->subscribeToUpdates(nullptr);
	}
}

QSize UniqueGiftMessagePart::countOptimalSize() {
	const auto height = resolveLayout(st::chatUniqueGiftMaxWidth);
	return { _layout.sectionWidth, height };
}

QSize UniqueGiftMessagePart::countCurrentSize(int newWidth) {
	return { newWidth, resolveLayout(newWidth) };
}

int UniqueGiftMessagePart::resolveLayout(int outerWidth) {
	_layout = Ui::UniqueGiftMessageBubble::ResolveLayout(
		st::chatUniqueMessageBubble,
		st::chatUniqueMessagePadding,
		outerWidth,
		_text);
	return _layout.sectionHeight;
}

ButtonPart::ButtonPart(
	const QString &text,
	QMargins margins,
	Fn<void()> repaint,
	ClickHandlerPtr link,
	QColor bg)
: _text(st::semiboldTextStyle, text)
, _margins(margins)
, _bg(bg)
, _size(
	(_text.maxWidth()
		+ st::msgServiceGiftBoxButtonHeight
		+ st::msgServiceGiftBoxButtonPadding.left()
		+ st::msgServiceGiftBoxButtonPadding.right()),
	st::msgServiceGiftBoxButtonHeight)
, _link(std::move(link))
, _stars([=](const QRect &) {
	repaint();
}, Ui::Premium::MiniStarsType::SlowStars)
, _repaint(std::move(repaint)) {
}

void ButtonPart::draw(
		QPainter &p,
		not_null<const MediaGeneric*> owner,
		const PaintContext &context,
		int outerWidth) const {
	auto hq = PainterHighQualityEnabler(p);

	const auto customColors = (_bg.alpha() > 0);

	const auto position = QPoint(
		(outerWidth - width()) / 2 + _margins.left(),
		_margins.top());
	p.translate(position);

	p.setPen(Qt::NoPen);
	p.setBrush(customColors ? QBrush(_bg) : context.st->msgServiceBg());
	const auto radius = _size.height() / 2.;
	const auto r = Rect(_size);
	p.drawRoundedRect(r, radius, radius);

	auto white = QColor(255, 255, 255);
	const auto fg = customColors ? white : context.st->msgServiceFg()->c;
	if (!_starsLastColor || *_starsLastColor != fg) {
		_starsLastColor = fg;
		_stars.setColorOverride(QGradientStops{
			{ 0., anim::with_alpha(fg, .3) },
			{ 1., fg },
		});
		const auto padding = _size.height() / 2;
		_stars.setCenter(
			Rect(_size) - QMargins(padding, 0, padding, 0));
	}

	auto clipPath = QPainterPath();
	clipPath.addRoundedRect(r, radius, radius);
	p.setClipPath(clipPath);
	_stars.setPaused(context.paused);
	_stars.paint(p);
	p.setClipping(false);

	if (_ripple) {
		const auto opacity = p.opacity();
		const auto ripple = customColors
			? anim::with_alpha(fg, .3)
			: context.messageStyle()->msgWaveformInactive->c;
		p.setOpacity(st::historyPollRippleOpacity);
		_ripple->paint(
			p,
			0,
			0,
			width(),
			&ripple);
		p.setOpacity(opacity);
	}

	p.setPen(fg);
	_text.draw(
		p,
		{
			.position = { 0, (_size.height() - _text.minHeight()) / 2 },
			.availableWidth = _size.width(),
			.align = style::al_top,
			.palette = context.textPalette,
			.paused = context.paused,
		});

	p.translate(-position);
}

TextState ButtonPart::textState(
		QPoint point,
		StateRequest request,
		int outerWidth) const {
	point -= QPoint{
		(outerWidth - width()) / 2 + _margins.left(),
		_margins.top()
	};
	if (QRect(QPoint(), _size).contains(point)) {
		auto result = TextState();
		result.link = _link;
		_lastPoint = point;
		return result;
	}
	return {};
}

void ButtonPart::clickHandlerPressedChanged(
		const ClickHandlerPtr &p,
		bool pressed) {
	if (p != _link) {
		return;
	} else if (pressed) {
		if (!_ripple) {
			const auto radius = _size.height() / 2;
			_ripple = std::make_unique<Ui::RippleAnimation>(
				st::defaultRippleAnimation,
				Ui::RippleAnimation::RoundRectMask(_size, radius),
				_repaint);
		}
		_ripple->add(_lastPoint);
	} else if (_ripple) {
		_ripple->lastStop();
	}
}

QSize ButtonPart::countOptimalSize() {
	return {
		_margins.left() + _size.width() + _margins.right(),
		_margins.top() + _size.height() + _margins.bottom(),
	};
}

QSize ButtonPart::countCurrentSize(int newWidth) {
	return optimalSize();
}

} // namespace

auto GenerateUniqueGiftMedia(
	not_null<Element*> parent,
	Element *replacing,
	UniqueGiftMediaDescriptor descriptor)
-> Fn<void(
		not_null<MediaGeneric*>,
		Fn<void(std::unique_ptr<MediaGenericPart>)>)> {
	return [=](
			not_null<MediaGeneric*> media,
			Fn<void(std::unique_ptr<MediaGenericPart>)> push) {
		auto pushText = [&](
				TextWithEntities text,
				const style::TextStyle &st,
				QColor color,
				QMargins margins) {
			if (text.empty()) {
				return;
			}
			push(std::make_unique<TextPartColored>(
				std::move(text),
				margins,
				[color](const auto&) { return color; },
				st));
		};

		const auto item = parent->data();
		const auto gift = descriptor.gift;
		const auto outgoing = descriptor.upgrade ? !item->out() : item->out();

		const auto white = QColor(255, 255, 255);
		const auto sticker = [=] {
			using Tag = ChatHelpers::StickerLottieSize;
			return StickerInBubblePart::Data{
				.sticker = gift->model.document,
				.size = st::chatIntroStickerSize,
				.cacheTag = Tag::ChatIntroHelloSticker,
			};
		};
		push(std::make_unique<StickerInBubblePart>(
			parent,
			replacing,
			sticker,
			st::chatUniqueStickerPadding));
		const auto peer = parent->history()->peer;
		pushText(
			tr::bold(peer->isSelf()
				? (gift->crafted
					? tr::lng_action_gift_crafted_subtitle(tr::now)
					: tr::lng_action_gift_self_subtitle(tr::now))
				: peer->isServiceUser()
				? tr::lng_gift_link_label_gift(tr::now)
				: (outgoing
					? tr::lng_action_gift_sent_subtitle
					: tr::lng_action_gift_got_subtitle)(
						tr::now,
						lt_user,
						peer->shortName())),
			st::chatUniqueTitle,
			white,
			st::chatUniqueTitlePadding);
		pushText(
			tr::bold(Data::UniqueGiftName(*gift)),
			st::chatUniqueTextStyle,
			gift->backdrop.textColor,
			st::chatUniqueTextPadding);

		if (const auto by = gift->releasedBy) {
			const auto handler = std::make_shared<LambdaClickHandler>([=] {
				Ui::GiftReleasedByHandler(by);
			});
			push(std::make_unique<TextBubblePart>(
				tr::lng_gift_released_by(
					tr::now,
					lt_name,
					tr::link('@' + by->username()),
					tr::marked),
				st::giftBoxReleasedByMargin,
				gift->backdrop,
				handler));
		}

		const auto name = [](const Data::UniqueGiftAttribute &value) {
			return tr::bold(value.name);
		};
		auto attributes = std::vector<AttributeTable::Entry>{
			{ tr::lng_gift_unique_model(tr::now), name(gift->model) },
			{ tr::lng_gift_unique_symbol(tr::now), name(gift->pattern) },
			{ tr::lng_gift_unique_backdrop(tr::now), name(gift->backdrop) },
		};
		const auto tableAddedMargins = gift->releasedBy
			? QMargins(0, st::chatUniqueAuthorSkip, 0, 0)
			: QMargins();
		push(std::make_unique<AttributeTable>(
			std::move(attributes),
			st::chatUniqueTextPadding + tableAddedMargins,
			[c = gift->backdrop.textColor](const auto&) { return c; },
			[](const auto&) { return QColor(255, 255, 255); }));
		if (!descriptor.message.empty()
			|| !descriptor.messagePlaceholder.isEmpty()) {
			auto image = descriptor.messageAuthor
				? Ui::MakeUserpicThumbnail(descriptor.messageAuthor, true)
				: Ui::MakeHiddenAuthorThumbnail();
			push(std::make_unique<UniqueGiftMessagePart>(
				parent,
				descriptor.message,
				descriptor.messagePlaceholder,
				std::move(image)));
		}

		if (descriptor.skipViewAction
			|| (parent->context() == Context::MediaEditor)) {
			push(std::make_unique<LambdaGenericPart>(
				QSize(0, st::chatUniqueButtonPadding.bottom()),
				nullptr));
		} else {
			auto link = OpenStarGiftLink(item);
			push(std::make_unique<ButtonPart>(
				tr::lng_sticker_premium_view(tr::now),
				st::chatUniqueButtonPadding,
				[=] { parent->repaint(); },
				std::move(link),
				anim::with_alpha(gift->backdrop.patternColor, 0.75)));
		}
	};
}

auto UniqueGiftBg(
	not_null<Element*> view,
	std::shared_ptr<Data::UniqueGift> gift,
	std::shared_ptr<UniqueGiftBgCache> cache)
-> Fn<void(
		QPainter&,
		const Ui::ChatPaintContext&,
		not_null<const MediaGeneric*>)> {
	struct State {
		std::unique_ptr<Ui::Text::CustomEmoji> pattern;
	};
	if (!cache) {
		cache = std::make_shared<UniqueGiftBgCache>();
	}
	const auto state = std::make_shared<State>();
	state->pattern = view->history()->owner().customEmojiManager().create(
		gift->pattern.document,
		[=] { view->repaint(); },
		Data::CustomEmojiSizeTag::Large);
	[[maybe_unused]] const auto preload = state->pattern->ready();

	return [=](
			QPainter &p,
			const Ui::ChatPaintContext &context,
			not_null<const MediaGeneric*> media) {
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		const auto webpreview = (media.get() != view->media());
		const auto sub = webpreview ? 0 : (st::chatUniqueGiftBorder / 2);
		const auto thickness = webpreview ? 0 : st::chatUniqueGiftBorder * 2;
		const auto removed = thickness + sub;
		const auto radius = webpreview
			? st::roundRadiusLarge
			: (st::msgServiceGiftBoxRadius - thickness + sub);
		const auto full = QRect(0, 0, media->width(), media->height());
		const auto inner = full.marginsRemoved(
			{ removed, removed, removed, removed });
		if (!webpreview) {
			auto pen = context.st->msgServiceBg()->p;
			pen.setWidthF(thickness);
			p.setPen(pen);
			p.setBrush(Qt::transparent);
			p.drawRoundedRect(inner, radius, radius);
		}
		auto gradient = QRadialGradient(inner.center(), inner.height() / 2);
		gradient.setStops({
			{ 0., gift->backdrop.centerColor },
			{ 1., gift->backdrop.edgeColor },
		});
		p.setBrush(gradient);
		p.setPen(Qt::NoPen);
		p.drawRoundedRect(inner, radius, radius);

		const auto shift = media->width() / 12;
		const auto outer = full.marginsAdded(Margins(shift));
		auto clipPath = QPainterPath();
		clipPath.addRoundedRect(inner, radius, radius);
		p.setClipPath(clipPath);
		Ui::PaintBgPoints(
			p,
			Ui::PatternBgPoints(),
			cache->patternCache,
			state->pattern.get(),
			*gift,
			outer);
		p.setClipping(false);

		const auto padding = webpreview
			? QMargins()
			: st::chatUniqueGiftBadgePadding;
		p.setClipRect(inner.marginsAdded(padding));

		const auto burned = gift->burned;
		const auto burnedBg = Info::PeerGifts::BurnedBadgeBg();
		auto badge = Info::PeerGifts::GiftBadge{
			.text = (burned
				? tr::lng_gift_burned_tag(tr::now)
				: tr::lng_gift_collectible_tag(tr::now)),
			.bg1 = (burned ? burnedBg : gift->backdrop.edgeColor),
			.bg2 = (burned ? burnedBg : gift->backdrop.patternColor),
			.fg = (burned ? st::white->c : gift->backdrop.textColor),
		};
		if (cache->badgeCache.isNull() || cache->badgeKey != badge) {
			cache->badgeKey = badge;
			cache->badgeCache = ValidateRotatedBadge(badge, padding);
		}
		const auto badgeRatio = cache->badgeCache.devicePixelRatio();
		const auto badgeWidth = cache->badgeCache.width() / badgeRatio;
		p.drawImage(
			inner.x() + inner.width() - badgeWidth,
			inner.y(),
			cache->badgeCache);
		p.setClipping(false);
	};
}

auto GenerateUniqueGiftPreview(
	not_null<Element*> parent,
	Element *replacing,
	std::shared_ptr<Data::UniqueGift> gift)
-> Fn<void(
		not_null<MediaGeneric*>,
		Fn<void(std::unique_ptr<MediaGenericPart>)>)> {
	return [=](
			not_null<MediaGeneric*> media,
			Fn<void(std::unique_ptr<MediaGenericPart>)> push) {
		const auto sticker = [=] {
			using Tag = ChatHelpers::StickerLottieSize;
			return StickerInBubblePart::Data{
				.sticker = gift->model.document,
				.size = st::chatIntroStickerSize,
				.cacheTag = Tag::ChatIntroHelloSticker,
			};
		};
		push(std::make_unique<StickerInBubblePart>(
			parent,
			replacing,
			sticker,
			st::chatUniquePreviewPadding));
	};
}

auto GenerateAuctionPreview(
	not_null<Element*> parent,
	Element *replacing,
	std::shared_ptr<Data::StarGift> gift,
	Data::UniqueGiftBackdrop backdrop)
-> Fn<void(
		not_null<MediaGeneric*>,
		Fn<void(std::unique_ptr<MediaGenericPart>)>)> {
	return [=](
			not_null<MediaGeneric*> media,
			Fn<void(std::unique_ptr<MediaGenericPart>)> push) {
		const auto sticker = [=] {
			using Tag = ChatHelpers::StickerLottieSize;
			return StickerInBubblePart::Data{
				.sticker = gift->document,
				.size = st::chatIntroStickerSize,
				.cacheTag = Tag::ChatIntroHelloSticker,
			};
		};
		push(std::make_unique<StickerInBubblePart>(
			parent,
			replacing,
			sticker,
			st::webPageAuctionPreviewPadding));
		const auto name = gift->unique
			? Data::UniqueGiftName(*gift->unique)
			: gift->resellTitle;
		if (!name.isEmpty()) {
			push(std::make_unique<TextPartColored>(
				tr::bold(name),
				QMargins(0, 0, 0, st::defaultVerticalListSkip),
				[c = backdrop.textColor](const auto&) { return c; },
				st::chatUniqueTitle));
		}
		if (const auto all = gift->limitedCount) {
			push(std::make_unique<TextPartColored>(
				tr::lng_boosts_list_tab_gifts(
					tr::now,
					lt_count_decimal,
					all,
					tr::marked),
				QMargins(0, 0, 0, st::webPageAuctionPreviewPadding.top()),
				[c = backdrop.textColor](const auto&) { return c; },
				st::chatUniqueTextStyle));
		}
	};
}

auto AuctionBg(
	not_null<Element*> view,
	Data::UniqueGiftBackdrop backdrop,
	std::shared_ptr<Data::StarGift> gift,
	TimeId startDate,
	TimeId endDate)
-> Fn<void(
		QPainter&,
		const Ui::ChatPaintContext&,
		not_null<const MediaGeneric*>)> {
	struct State {
		std::unique_ptr<Ui::Text::CustomEmoji> pattern;
		base::flat_map<float64, QImage> cache;
		std::optional<Ui::StarParticles> particles;
		std::unique_ptr<base::Timer> timer;
		crl::time pausedAt = 0;
		crl::time pauseOffset = 0;
	};
	const auto state = std::make_shared<State>();
	if (gift->unique && gift->unique->pattern.document) {
		state->pattern = view->history()->owner().customEmojiManager().create(
			gift->unique->pattern.document,
			[=] { view->repaint(); },
			Data::CustomEmojiSizeTag::Large);
	}
	state->particles.emplace(
		Ui::StarParticles::Type::RadialInside,
		25,
		st::lineWidth * 8);
	state->particles->setSpeed(0.05);
	state->particles->setColor(backdrop.textColor);

	return [=](
			QPainter &p,
			const Ui::ChatPaintContext &context,
			not_null<const MediaGeneric*> media) {
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		const auto webpreview = (media.get() != view->media());
		const auto radius = webpreview
			? st::roundRadiusLarge
			: st::msgServiceGiftBoxRadius;
		const auto full = QRect(0, 0, media->width(), media->height());
		auto gradient = QRadialGradient(full.center(), full.height() / 2);
		gradient.setStops({
			{ 0., backdrop.centerColor },
			{ 1., backdrop.edgeColor },
		});
		p.setBrush(gradient);
		p.drawRoundedRect(full, radius, radius);

		/*if (state->pattern) {
			const auto width = media->width();
			const auto shift = width / 12;
			const auto doubled = width + 2 * shift;
			const auto top = (webpreview ? 2 : 1) * (-shift);
			const auto outer = QRect(-shift, top, doubled, doubled);
			p.setClipRect(full);
			if (gift->unique) {
				Ui::PaintBgPoints(
					p,
					Ui::PatternBgPoints(),
					state->cache,
					state->pattern.get(),
					*gift->unique,
					outer);
			}
			p.setClipping(false);
		}*/

		if (state->particles
			&& (view->context() != Context::MediaEditor)) {
			p.setClipRect(full);
			state->particles->paint(p, full, context.now, context.paused);
			p.setClipping(false);
		}

		const auto now = base::unixtime::now();
		const auto startsIn = std::max(startDate - now, 0);
		const auto left = std::max(endDate - now, 0);
		if ((startsIn > 0 || left > 0)
			&& (view->context() != Context::MediaEditor)) {
			if (!state->timer) {
				state->timer = std::make_unique<base::Timer>([=] {
					view->repaint();
				});
			}
			state->timer->callOnce(1000);
		} else if (state->timer) {
			state->timer = nullptr;
		}
		const auto still = (startsIn > 0) ? startsIn : left;
		const auto time = (still >= 3600)
			? u"%1:%2:%3"_q
			.arg(still / 3600)
			.arg((still % 3600) / 60, 2, 10, QChar('0'))
			.arg(still % 60, 2, 10, QChar('0'))
			: u"%1:%2"_q
			.arg(still / 60)
			.arg(still % 60, 2, 10, QChar('0'));
		const auto text = (startsIn > 0)
			? tr::lng_auction_join_starts_in(tr::now, lt_time, time)
			: (left > 0)
			? time
			: tr::lng_auctino_preview_finished(tr::now);

		const auto &font = st::webPageAuctionTimeFont;
		const auto textWidth = font->width(text);
		const auto padding = st::webPageAuctionTimerPadding;
		const auto timerWidth = textWidth + rect::m::sum::h(padding);
		const auto timerHeight = font->height + rect::m::sum::v(padding);
		const auto timerRadius = timerHeight / 2.;
		const auto timerRect = QRectF(
			padding.top(),
			padding.top(),
			timerWidth,
			timerHeight);

		p.setPen(Qt::NoPen);
		p.setBrush(st::slideFadeOutBg);
		p.drawRoundedRect(timerRect, timerRadius, timerRadius);

		p.setPen(backdrop.textColor);
		p.setFont(font);
		p.drawText(
			timerRect.x() + padding.left(),
			timerRect.y() + padding.top() + font->ascent,
			text);
	};
}

std::unique_ptr<MediaGenericPart> MakeGenericButtonPart(
		const QString &text,
		QMargins margins,
		Fn<void()> repaint,
		ClickHandlerPtr link,
		QColor bg) {
	return std::make_unique<ButtonPart>(text, margins, repaint, link, bg);
}

TextPartColored::TextPartColored(
	TextWithEntities text,
	QMargins margins,
	Fn<QColor(const PaintContext &)> color,
	const style::TextStyle &st,
	const base::flat_map<uint16, ClickHandlerPtr> &links,
	const Ui::Text::MarkedContext &context)
: MediaGenericTextPart(text, margins, st, links, context)
, _color(std::move(color)) {
}

void TextPartColored::setupPen(
		QPainter &p,
		not_null<const MediaGeneric*> owner,
		const PaintContext &context) const {
	p.setPen(_color(context));
}

AttributeTable::AttributeTable(
	std::vector<Entry> entries,
	QMargins margins,
	Fn<QColor(const PaintContext &)> labelColor,
	Fn<QColor(const PaintContext &)> valueColor,
	const Ui::Text::MarkedContext &context)
: _margins(margins)
, _labelColor(std::move(labelColor))
, _valueColor(std::move(valueColor)) {
	for (const auto &entry : entries) {
		_parts.emplace_back();
		auto &part = _parts.back();
		part.label.setText(st::chatUniqueTextStyle, entry.label);
		part.value.setMarkedText(
			st::chatUniqueTextStyle,
			entry.value,
			kMarkupTextOptions,
			context);
	}
}

void AttributeTable::draw(
		QPainter &p,
		not_null<const MediaGeneric*> owner,
		const PaintContext &context,
		int outerWidth) const {
	const auto labelRight = _valueLeft - st::chatUniqueTableSkip;
	const auto palette = &context.st->serviceTextPalette();
	auto top = _margins.top();
	const auto paint = [&](
			const Ui::Text::String &text,
			int left,
			int availableWidth,
			style::align align) {
		text.draw(p, {
			.position = { left, top },
			.outerWidth = outerWidth,
			.availableWidth = availableWidth,
			.align = align,
			.palette = palette,
			.spoiler = Ui::Text::DefaultSpoilerCache(),
			.now = context.now,
			.pausedEmoji = context.paused || On(PowerSaving::kEmojiChat),
			.pausedSpoiler = context.paused || On(PowerSaving::kChatSpoiler),
			.elisionLines = 1,
		});
	};
	const auto forLabel = labelRight - _margins.left();
	const auto forValue = width() - _valueLeft - _margins.right();
	for (const auto &part : _parts) {
		p.setPen(_labelColor(context));
		paint(part.label, _margins.left(), forLabel, style::al_topright);
		p.setPen(_valueColor(context));
		paint(part.value, _valueLeft, forValue, style::al_topleft);
		top += st::normalFont->height + st::chatUniqueRowSkip;
	}
}

TextState AttributeTable::textState(
		QPoint point,
		StateRequest request,
		int outerWidth) const {
	auto top = _margins.top();
	for (const auto &part : _parts) {
		const auto height = st::normalFont->height + st::chatUniqueRowSkip;
		if (point.y() >= top && point.y() < top + height) {
			point -= QPoint((outerWidth - width()) / 2 + _valueLeft, top);
			auto result = TextState();
			auto forText = request.forText();
			forText.align = style::al_topleft;
			result.link = part.value.getState(point, width(), forText).link;
			return result;
		}
		top += height;
	}
	return {};
}

QSize AttributeTable::countOptimalSize() {
	auto maxLabel = 0;
	auto maxValue = 0;
	for (const auto &part : _parts) {
		maxLabel = std::max(maxLabel, part.label.maxWidth());
		maxValue = std::max(maxValue, part.value.maxWidth());
	}
	const auto skip = st::chatUniqueTableSkip;
	const auto row = st::normalFont->height + st::chatUniqueRowSkip;
	const auto height = int(_parts.size()) * row - st::chatUniqueRowSkip;
	return {
		_margins.left() + maxLabel + skip + maxValue + _margins.right(),
		_margins.top() + height + _margins.bottom(),
	};
}

QSize AttributeTable::countCurrentSize(int newWidth) {
	const auto skip = st::chatUniqueTableSkip;
	const auto width = newWidth - _margins.left() - _margins.right() - skip;
	auto maxLabel = 0;
	auto maxValue = 0;
	for (const auto &part : _parts) {
		maxLabel = std::max(maxLabel, part.label.maxWidth());
		maxValue = std::max(maxValue, part.value.maxWidth());
	}
	if (width <= 0 || !maxLabel) {
		_valueLeft = _margins.left();
	} else if (!maxValue) {
		_valueLeft = newWidth - _margins.right();
	} else {
		_valueLeft = _margins.left()
			+ int((int64(maxLabel) * width) / (maxLabel + maxValue))
			+ skip;
	}
	return { newWidth, minHeight() };
}

} // namespace HistoryView
