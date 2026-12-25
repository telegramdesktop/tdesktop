/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/media/history_view_premium_gift.h"

#include "api/api_credits.h" // InputSavedStarGiftId
#include "api/api_premium.h"
#include "apiwrap.h"
#include "boxes/gift_premium_box.h" // ResolveGiftCode
#include "boxes/star_gift_box.h" // GiftReleasedByHandler
#include "chat_helpers/stickers_gift_box_pack.h"
#include "core/application.h"
#include "core/click_handler_types.h" // ClickHandlerContext
#include "core/local_url_handlers.h"
#include "data/stickers/data_custom_emoji.h"
#include "data/data_channel.h"
#include "data/data_credits.h"
#include "data/data_document.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "history/view/history_view_element.h"
#include "history/history.h"
#include "history/history_item.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "settings/sections/settings_credits.h" // Settings::CreditsId
#include "settings/sections/settings_premium.h" // Settings::ShowGiftPremium
#include "settings/settings_credits_graphics.h" // GiftedCreditsBox
#include "ui/chat/chat_style.h"
#include "ui/controls/ton_common.h" // kNanosInOne
#include "ui/layers/generic_box.h"
#include "ui/text/text_utilities.h"
#include "window/window_session_controller.h"

#include "styles/style_chat.h"

#include <QtGui/QPainter>

namespace HistoryView {
namespace {

[[nodiscard]] bool MatchesCollectibleReceipt(
		const Data::SavedStarGift &saved,
		const Data::GiftCode &receipt,
		const QString &slug,
		const Data::SavedStarGiftId &lookupId,
		PeerId peerId) {
	const auto unique = saved.info.unique.get();
	if (!unique) {
		if (receipt.unique) {
			return (receipt.refunded || saved.refunded)
				&& saved.info.id == receipt.unique->initialGiftId
				&& saved.manageId == lookupId;
		}
		return receipt.upgraded && saved.info.id == receipt.stargiftId;
	}
	const auto profile = unique->hostId ? unique->hostId : unique->ownerId;
	return unique->slug == slug
		&& profile == peerId
		&& saved.manageId
		&& !saved.refunded;
}

} // namespace

PremiumGift::PremiumGift(
	not_null<Element*> parent,
	not_null<Data::MediaGiftBox*> gift)
: _parent(parent)
, _gift(gift)
, _data(*gift->gift()) {
}

PremiumGift::~PremiumGift() = default;

int PremiumGift::top() {
	return (starGift() || tonGift())
		? st::msgServiceStarGiftStickerTop
		: st::msgServiceGiftBoxStickerTop;
}

int PremiumGift::width() {
	return st::msgServiceStarGiftBoxWidth;
}

QSize PremiumGift::size() {
	return (starGift() || tonGift())
		? QSize(
			st::msgServiceStarGiftStickerSize,
			st::msgServiceStarGiftStickerSize)
		: QSize(
			st::msgServiceGiftBoxStickerSize,
			st::msgServiceGiftBoxStickerSize);
}

TextWithEntities PremiumGift::title() {
	if (tonGift()) {
		return tr::lng_gift_ton_amount(
			tr::now,
			lt_count_decimal,
			CreditsAmount(0, _data.count, CreditsType::Ton).value(),
			tr::marked);
	} else if (starGift()) {
		const auto peer = _parent->history()->peer;
		const auto to = _data.auctionTo ? _data.auctionTo : peer.get();
		return peer->isSelf()
			? tr::lng_action_gift_self_subtitle(tr::now, tr::marked)
			: (peer->isServiceUser() && _data.channelFrom)
			? tr::lng_action_gift_got_subtitle(
				tr::now,
				lt_user,
				tr::marked()
					.append(Ui::Text::SingleCustomEmoji(
						peer->owner().customEmojiManager(
						).peerUserpicEmojiData(_data.channelFrom)))
					.append(' ')
					.append(_data.channelFrom->shortName()),
				tr::marked)
			: (!_data.auctionTo && peer->isServiceUser())
			? tr::lng_gift_link_label_gift(tr::now, tr::marked)
			: (outgoingGift()
				? tr::lng_action_gift_sent_subtitle
				: tr::lng_action_gift_got_subtitle)(
					tr::now,
					lt_user,
					tr::marked()
						.append(Ui::Text::SingleCustomEmoji(
							to->owner().customEmojiManager(
							).peerUserpicEmojiData(to)))
						.append(' ')
						.append(to->shortName()),
					tr::marked);
	} else if (creditsPrize()) {
		return tr::lng_prize_title(tr::now, tr::marked);
	} else if (const auto stars = credits()) {
		return tr::lng_gift_stars_title(tr::now, lt_count_decimal, stars, tr::marked);
	}
	return gift()
		? tr::lng_action_gift_premium_months(
			tr::now,
			lt_count,
			premiumMonths(),
			tr::marked)
		: _data.unclaimed
		? tr::lng_prize_unclaimed_title(tr::now, tr::marked)
		: tr::lng_prize_title(tr::now, tr::marked);
}

TextWithEntities PremiumGift::author() {
	if (!_data.stargiftReleasedBy) {
		return {};
	}
	return tr::lng_gift_released_by(
		tr::now,
		lt_name,
		tr::link('@' + _data.stargiftReleasedBy->username()),
		tr::marked);
}

TextWithEntities PremiumGift::subtitle() {
	if (tonGift()) {
		return tr::lng_action_gift_got_ton(tr::now, tr::marked);
	} else if (starGift()) {
		const auto toChannel = _data.channel
			&& _parent->history()->peer->isServiceUser();
		return !_data.message.empty()
			? _data.message
			: _data.refunded
			? tr::lng_action_gift_refunded(tr::now, tr::rich)
			: outgoingGift()
			? (_data.auctionTo
				? tr::lng_action_gift_self_auction(
					tr::now,
					lt_cost,
					tr::lng_action_gift_for_stars(
						tr::now,
						lt_count_decimal,
						_data.starsBid,
						tr::marked),
					tr::rich)
				: _data.starsUpgradedBySender
				? tr::lng_action_gift_sent_upgradable(
					tr::now,
					lt_user,
					tr::bold(_parent->history()->peer->shortName()),
					tr::rich)
				: tr::lng_action_gift_sent_text(
					tr::now,
					lt_count_decimal,
					_data.starsConverted,
					lt_user,
					tr::bold(_parent->history()->peer->shortName()),
					tr::rich))
			: _data.starsUpgradedBySender
			? tr::lng_action_gift_got_upgradable_text(tr::now, tr::rich)
			: (_data.starsToUpgrade
				&& !_data.converted
				&& _parent->history()->peer->isSelf())
			? tr::lng_action_gift_self_about_unique(tr::now, tr::rich)
			: (_data.starsToUpgrade
				&& !_data.converted
				&& _parent->history()->peer->isServiceUser()
				&& _data.channel)
			? tr::lng_action_gift_channel_about_unique(tr::now, tr::rich)
			: (!_data.converted && !_data.starsConverted)
			? (_data.saved
				? (toChannel
					? tr::lng_action_gift_can_remove_channel
					: tr::lng_action_gift_can_remove_text)
				: (toChannel
					? tr::lng_action_gift_got_gift_channel
					: tr::lng_action_gift_got_gift_text))(tr::now, tr::rich)
			: (_data.converted
				? (toChannel
					? tr::lng_gift_channel_got
					: tr::lng_gift_got_stars)
				: _parent->history()->peer->isSelf()
				? tr::lng_action_gift_self_about
				: toChannel
				? tr::lng_action_gift_channel_about
				: tr::lng_action_gift_got_stars_text)(
					tr::now,
					lt_count,
					_data.starsConverted,
					tr::rich);
	}
	const auto isCreditsPrize = creditsPrize();
	if (const auto count = credits(); count && !isCreditsPrize) {
		return outgoingGift()
			? tr::lng_gift_stars_outgoing(
				tr::now,
				lt_user,
				tr::bold(_parent->history()->peer->shortName()),
				tr::rich)
			: tr::lng_gift_stars_incoming(tr::now, tr::marked);
	} else if (gift()) {
		return !_data.message.empty()
			? _data.message
			: tr::lng_action_gift_premium_about(tr::now, tr::rich);
	}
	const auto name = _data.channel ? _data.channel->name() : "channel";
	auto result = (_data.unclaimed
		? tr::lng_prize_unclaimed_about
		: _data.viaGiveaway
		? tr::lng_prize_about
		: tr::lng_prize_gift_about)(
			tr::now,
			lt_channel,
			tr::bold(name),
			tr::rich);
	result.append("\n\n");
	result.append(isCreditsPrize
		? tr::lng_prize_credits(
			tr::now,
			lt_amount,
			tr::lng_prize_credits_amount(
				tr::now,
				lt_count_decimal,
				credits(),
				tr::marked),
			tr::rich)
		: (_data.unclaimed
			? tr::lng_prize_unclaimed_duration
			: _data.viaGiveaway
			? tr::lng_prize_duration
			: tr::lng_prize_gift_duration)(
				tr::now,
				lt_duration,
				tr::bold(GiftDuration(premiumDays())),
				tr::rich));
	return result;
}

rpl::producer<QString> PremiumGift::button() {
	return (starGift() && outgoingGift())
		? tr::lng_sticker_premium_view()
		: creditsPrize()
		? tr::lng_view_button_giftcode()
		: (starGift() && _data.starsUpgradedBySender && !_data.upgraded)
		? tr::lng_gift_view_unpack()
		: (gift() && (outgoingGift() || !_data.unclaimed))
		? tr::lng_sticker_premium_view()
		: tr::lng_prize_open();
}

std::optional<Ui::Premium::MiniStarsType> PremiumGift::buttonMinistars() {
	return tonGift()
		? Ui::Premium::MiniStarsType::SlowDiamondStars
		: Ui::Premium::MiniStarsType::SlowStars;
}

ClickHandlerPtr PremiumGift::createViewLink() {
	if (tonGift()) {
		const auto lifetime = std::make_shared<rpl::lifetime>();
		return std::make_shared<LambdaClickHandler>([=](ClickContext context) {
			const auto my = context.other.value<ClickHandlerContext>();
			const auto weak = my.sessionWindow;
			if (const auto window = weak.get()) {
				window->session().credits().tonLoad();
				*lifetime = window->session().credits().tonLoadedValue(
				) | rpl::filter([=] {
					if (const auto window = weak.get()) {
						return window->session().credits().tonLoaded();
					}
					return false;
				}) | rpl::take(1) | rpl::on_next([=] {
					if (const auto window = weak.get()) {
						window->showSettings(Settings::CurrencyId());
					}
				});
			}
		});
	}
	if (auto link = OpenStarGiftLink(_parent->data())) {
		return link;
	}
	const auto from = _gift->from();
	const auto peer = _parent->history()->peer;
	const auto date = _parent->data()->date();
	const auto data = *_gift->gift();
	const auto showForWeakWindow = [=](
			base::weak_ptr<Window::SessionController> weak) {
		const auto controller = weak.get();
		if (!controller) {
			return;
		}
		const auto selfId = controller->session().userPeerId();
		const auto sent = (from->id == selfId);
		if (creditsPrize()) {
			controller->show(Box(
				Settings::CreditsPrizeBox,
				controller,
				data,
				date));
		} else if (data.type == Data::GiftType::Credits) {
			const auto to = sent ? peer : peer->session().user();
			controller->show(Box(
				Settings::GiftedCreditsBox,
				controller,
				from,
				to,
				data.count,
				date));
		} else if (data.slug.isEmpty()) {
			const auto days = data.count;
			Settings::ShowGiftPremium(controller, peer, days, sent);
		} else {
			const auto fromId = from->id;
			const auto toId = sent ? peer->id : selfId;
			ResolveGiftCode(controller, data.slug, fromId, toId);
		}
	};
	return std::make_shared<LambdaClickHandler>([=](ClickContext context) {
		showForWeakWindow(
			context.other.value<ClickHandlerContext>().sessionWindow);
	});
}

ClickHandlerPtr PremiumGift::authorLink() {
	if (const auto by = _data.stargiftReleasedBy) {
		if (!_authorLink) {
			_authorLink = std::make_shared<LambdaClickHandler>([=] {
				Ui::GiftReleasedByHandler(by);
			});
		}
		return _authorLink;
	}
	return nullptr;
}

int PremiumGift::buttonSkip() {
	return st::msgServiceGiftBoxButtonMargins.top();
}

void PremiumGift::draw(
		QPainter &p,
		const PaintContext &context,
		const QRect &geometry) {
	if (_sticker) {
		_sticker->draw(p, context, geometry);
	} else {
		ensureStickerCreated();
	}
}

QImage PremiumGift::cornerTag(const PaintContext &context) {
	auto badge = Info::PeerGifts::GiftBadge();
	if (_data.unique) {
		const auto burned = _data.unique->burned;
		const auto burnedBg = Info::PeerGifts::BurnedBadgeBg();
		badge = {
			.text = (burned
				? tr::lng_gift_burned_tag(tr::now)
				: tr::lng_gift_collectible_tag(tr::now)),
			.bg1 = (burned ? burnedBg : _data.unique->backdrop.edgeColor),
			.bg2 = (burned ? burnedBg : _data.unique->backdrop.patternColor),
			.fg = (burned ? st::white->c : _data.unique->backdrop.textColor),
		};
	} else if (const auto count = _data.limitedCount) {
		badge = {
			.text = ((count == 1)
				? tr::lng_gift_limited_of_one(tr::now)
				: tr::lng_gift_limited_of_count(
					tr::now,
					lt_amount,
					(((count % 1000) && (count < 10'000))
						? Lang::FormatCountDecimal(count)
						: Lang::FormatCountToShort(count).string))),
			.bg1 = context.st->msgServiceBg()->c,
			.fg = context.st->msgServiceFg()->c,
		};
	} else {
		return {};
	}
	if (_badgeCache.isNull() || _badgeKey != badge) {
		_badgeKey = badge;
		_badgeCache = ValidateRotatedBadge(
			badge,
			st::msgServiceGiftBoxBadgePadding);
	}
	return _badgeCache;
}

bool PremiumGift::hideServiceText() {
	return !gift();
}

void PremiumGift::stickerClearLoopPlayed() {
	if (_sticker) {
		_sticker->stickerClearLoopPlayed();
	}
}

std::unique_ptr<StickerPlayer> PremiumGift::stickerTakePlayer(
		not_null<DocumentData*> data,
		const Lottie::ColorReplacements *replacements) {
	return _sticker
		? _sticker->stickerTakePlayer(data, replacements)
		: nullptr;
}

bool PremiumGift::hasHeavyPart() {
	return (_sticker ? _sticker->hasHeavyPart() : false);
}

void PremiumGift::unloadHeavyPart() {
	if (_sticker) {
		_sticker->unloadHeavyPart();
	}
}

bool PremiumGift::outgoingGift() const {
	const auto out = _parent->data()->out();
	return gift() && (_data.auctionTo || (starGiftUpgrade() ? !out : out));
}

bool PremiumGift::gift() const {
	return _data.slug.isEmpty() || !_data.channel;
}

bool PremiumGift::tonGift() const {
	return (_data.type == Data::GiftType::Ton);
}

bool PremiumGift::starGift() const {
	return (_data.type == Data::GiftType::StarGift);
}

bool PremiumGift::starGiftUpgrade() const {
	return (_data.type == Data::GiftType::StarGift) && _data.upgrade;
}

bool PremiumGift::creditsPrize() const {
	return _data.viaGiveaway
		&& (_data.type == Data::GiftType::Credits)
		&& !_data.slug.isEmpty();
}

int PremiumGift::credits() const {
	return (_data.type == Data::GiftType::Credits) ? _data.count : 0;
}

int PremiumGift::premiumDays() const {
	return (_data.type == Data::GiftType::Premium) ? _data.count : 0;
}

int PremiumGift::premiumMonths() const {
	return premiumDays() / 30;
}

void PremiumGift::ensureStickerCreated() const {
	if (_sticker) {
		return;
	} else if (tonGift()) {
		const auto &session = _parent->history()->session();
		const auto &packs = session.giftBoxStickersPacks();
		const auto count = _data.count / Ui::kNanosInOne;
		if (const auto document = packs.tonLookup(count)) {
			if (document->sticker()) {
				const auto skipPremiumEffect = false;
				_sticker.emplace(_parent, document, skipPremiumEffect, _parent);
				_sticker->setStopOnLastFrame(true);
				_sticker->initSize(st::msgServiceGiftBoxStickerSize);
			}
		}
		return;
	} else if (const auto document = _data.document) {
		const auto sticker = document->sticker();
		Assert(sticker != nullptr);
		_sticker.emplace(_parent, document, false, _parent);
		_sticker->setPlayingOnce(true);
		_sticker->initSize(st::msgServiceStarGiftStickerSize);
		_parent->repaint();
		return;
	}
	const auto &session = _parent->history()->session();
	const auto &packs = session.giftBoxStickersPacks();
	const auto count = credits();
	const auto months = count
		? packs.monthsForStars(count)
		: premiumMonths();
	if (const auto document = packs.lookup(months)) {
		if (document->sticker()) {
			const auto skipPremiumEffect = false;
			_sticker.emplace(_parent, document, skipPremiumEffect, _parent);
			_sticker->setStopOnLastFrame(true);
			_sticker->initSize(st::msgServiceGiftBoxStickerSize);
		}
	}
}

ClickHandlerPtr OpenStarGiftLink(not_null<HistoryItem*> item) {
	const auto media = item->media();
	const auto gift = media ? media->gift() : nullptr;
	if (!gift || gift->type != Data::GiftType::StarGift) {
		return nullptr;
	}
	const auto data = *gift;
	const auto itemId = item->fullId();
	const auto upgradedMsgId = data.upgraded
		? data.realGiftMsgId
		: MsgId(0);
	const auto openInsteadId = (data.channel && data.channelSavedId)
		? Data::SavedStarGiftId::Chat(data.channel, data.channelSavedId)
		: data.realGiftMsgId
		? Data::SavedStarGiftId::User(data.realGiftMsgId)
		: Data::SavedStarGiftId();
	const auto slug = data.unique ? data.unique->slug : QString();
	const auto requesting = std::make_shared<bool>();
	return std::make_shared<LambdaClickHandler>([=](ClickContext context) {
		const auto my = context.other.value<ClickHandlerContext>();
		const auto weak = my.sessionWindow;
		const auto controller = weak.get();
		if (!controller) {
			return;
		} else if (data.unique && data.unique->burned) {
			controller->showToast(tr::lng_gift_burned_message(tr::now));
			return;
		}
		const auto showFallback = [=](const QString &slug) {
			if (Core::App().passcodeLocked()) {
				return;
			} else if (const auto window = weak.get()) {
				if (slug.isEmpty()) {
					Settings::ShowStarGiftViewBox(window, data, itemId);
				} else {
					Core::ResolveAndShowUniqueGift(window->uiShow(), slug);
				}
			}
		};
		if (!openInsteadId) {
			showFallback(slug);
			return;
		} else if (*requesting) {
			return;
		}
		*requesting = true;
		const auto requestSavedGift = [=](const QString &slug) {
			const auto window = weak.get();
			if (!window) {
				*requesting = false;
				return;
			}
			window->session().api().request(MTPpayments_GetSavedStarGift(
				MTP_vector<MTPInputSavedStarGift>(
					1,
					Api::InputSavedStarGiftId(openInsteadId))
			)).done([=](const MTPpayments_SavedStarGifts &result) {
				*requesting = false;
				if (const auto window = weak.get()) {
					const auto &response = result.data();
					window->session().data().processUsers(response.vusers());
					window->session().data().processChats(response.vchats());
					const auto owner = openInsteadId.chat()
						? openInsteadId.chat()
						: window->session().user();
					const auto &list = response.vgifts().v;
					const auto saved = list.empty()
						? std::nullopt
						: Api::FromTL(owner, list.front());
					if (!saved) {
						if (list.empty() || !slug.isEmpty()) {
							showFallback(slug);
						}
						return;
					}
					if (!slug.isEmpty()
						&& !MatchesCollectibleReceipt(
							*saved,
							data,
							slug,
							openInsteadId,
							owner->id)) {
						showFallback(slug);
						return;
					}
					if (Core::App().passcodeLocked()) {
						return;
					}
					Settings::ShowSavedStarGiftBox(window, owner, *saved);
				}
			}).fail([=](const MTP::Error &error) {
				*requesting = false;
				if (const auto window = weak.get()) {
					if (!Ui::ShowGiftErrorToast(window->uiShow(), error)) {
						if (slug.isEmpty()) {
							window->showToast(error.type());
						}
						showFallback(slug);
					}
				}
			}).send();
		};
		if (const auto msgId = upgradedMsgId) {
			const auto session = &controller->session();
			const auto owner = &controller->session().data();
			const auto processItem = [=](not_null<HistoryItem*> item) {
				const auto media = item->media();
				if (!media || !media->gift() || !media->gift()->unique) {
					*requesting = false;
					showFallback(slug);
					return;
				}
				// It is not possible to request a saved star gift
				// when it is transferred and does not belong to you.
				if (!media->gift()->transferred) {
					return requestSavedGift(media->gift()->unique->slug);
				}
				*requesting = false;
				showFallback(media->gift()->unique->slug);
			};
			if (const auto item = owner->nonChannelMessage(msgId)) {
				processItem(item);
			} else {
				session->api().requestMessageData(nullptr, msgId, [=] {
					if (const auto item = owner->nonChannelMessage(msgId)) {
						processItem(item);
					} else {
						requestSavedGift(slug);
					}
				});
			}
		} else {
			requestSavedGift(slug);
		}
	});
}

} // namespace HistoryView
