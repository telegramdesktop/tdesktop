/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "wallet/wallet_collectible_username.h"

#include "api/api_share_themes.h"
#include "base/unique_qptr.h"
#include "base/unixtime.h"
#include "boxes/share_box.h"
#include "boxes/star_gift_cover_box.h"
#include "data/data_peer.h"
#include "data/data_star_gift.h"
#include "gram/api/gram_api_nft.h"
#include "info/profile/info_profile_values.h"
#include "lang/lang_keys.h"
#include "main/session/session_show.h"
#include "main/main_session.h"
#include "settings/settings_credits_graphics.h"
#include "ui/boxes/collectible_info_box.h"
#include "ui/controls/table_rows.h"
#include "ui/controls/userpic_button.h"
#include "ui/effects/animations.h"
#include "ui/layers/generic_box.h"
#include "ui/painter.h"
#include "ui/toast/toast.h"
#include "ui/widgets/labels.h"
#include "ui/widgets/popup_menu.h"
#include "ui/wrap/padding_wrap.h"
#include "ui/wrap/table_layout.h"
#include "ui/wrap/vertical_layout.h"
#include "ui/abstract_button.h"
#include "ui/basic_click_handlers.h"
#include "ui/top_background_gradient.h"
#include "ui/vertical_list.h"
#include "wallet/wallet_address.h"
#include "wallet/wallet_chat_show.h"
#include "wallet/wallet_collectible_username_assign.h"
#include "wallet/wallet_content.h"
#include "wallet/wallet_session.h"

#include "styles/style_chat_helpers.h"
#include "styles/style_credits.h"
#include "styles/style_giveaway.h"
#include "styles/style_layers.h"
#include "styles/style_menu_icons.h"
#include "styles/style_wallet.h"

#include <QtGui/QClipboard>
#include <QtGui/QGuiApplication>

namespace Wallet {
namespace {

constexpr auto kSparklePeriod = crl::time(3000);
constexpr auto kSparkleIdleLimit = 5;
constexpr auto kSparkleShrink = 0.5;
constexpr auto kSparkleDim = 0.7;
constexpr auto kSparkleCount = 6;

struct Sparkle {
	QPoint center;
	float64 size = 0.;
	float64 opacity = 0.;
};

struct PreparedCover {
	QImage image;
	std::array<Sparkle, kSparkleCount> sparkles;
	QRect sparklesRect;
};

[[nodiscard]] Data::UniqueGiftBackdrop CollectibleBackdrop(
		const MTPDfragment_collectibleInfo &data) {
	if (const auto backdrop = data.vbackdrop()) {
		return ::Api::FromTL(backdrop->data());
	}
	auto result = Data::UniqueGiftBackdrop();
	result.centerColor = QColor(0x58, 0xB4, 0xC8);
	result.edgeColor = QColor(0x53, 0x8B, 0xC2);
	result.patternColor = QColor(0x07, 0x60, 0x9B);
	result.textColor = QColor(0xCD, 0xE8, 0xFD);
	return result;
}

[[nodiscard]] bool OwnedByWallet(
		not_null<Main::Session*> session,
		const Gram::NftItem &item) {
	if (item.realOwner.isEmpty()) {
		return false;
	}
	const auto mine = session->wallet().address();
	return mine
		&& (item.realOwner.compare(*mine, Qt::CaseInsensitive) == 0);
}

[[nodiscard]] QString UsernameLink(const Gram::NftItem &item) {
	return u"https://t.me/"_q + item.key;
}

void CopyUsernameLink(
		const std::shared_ptr<Main::SessionShow> &show,
		const QString &link) {
	QGuiApplication::clipboard()->setText(link);
	show->showToast({
		.text = { tr::lng_username_copied(tr::now) },
		.iconLottie = u"toast/voip_invite"_q,
		.iconLottieSize = st::toastLottieIconSize,
	});
}

[[nodiscard]] int CoverFullHeight() {
	return st::walletUsernameCoverHeight
		+ st::uniqueGiftActionHeight
		+ st::uniqueGiftBottom / 2;
}

[[nodiscard]] PreparedCover PrepareCover(
		const QString &name,
		const Data::UniqueGiftBackdrop &backdrop,
		int shift) {
	const auto width = st::boxWideWidth;
	const auto height = CoverFullHeight();
	const auto center = st::walletUsernameNameCenter;
	const auto nameCenter = center - shift;
	auto result = Ui::CreateTopBgGradient(
		QSize(width, height),
		backdrop.centerColor,
		backdrop.edgeColor,
		true,
		QPoint(0, center - height / 2));
	auto p = QPainter(&result);

	const auto &pattern = st::walletUsernamePattern;
	pattern.fill(
		p,
		QRect(QPoint((width - pattern.width()) / 2, 0), pattern.size()),
		backdrop.patternColor);

	const auto available = width - 2 * st::walletUsernameNameSkip;
	const auto min = st::walletUsernameNameMinFontSize;
	auto font = st::walletUsernameNameFont;
	auto textWidth = font->width(name);
	while (textWidth > available && font->size() > min) {
		font = style::font(font->size() - 1, font->flags(), font->family());
		textWidth = font->width(name);
	}
	const auto left = (width - textWidth) / 2;
	const auto top = nameCenter - font->height / 2;
	const auto white = QColor(255, 255, 255);
	p.setFont(font);
	p.setPen(white);
	p.drawText(left, top + font->ascent, name);
	p.end();

	const auto start = QPoint(left, nameCenter);
	const auto end = QPoint(left + textWidth, nameCenter);
	const auto size = float64(st::walletUsernameSparkleSize);
	const auto sparkles = std::array<Sparkle, kSparkleCount>{ {
		{ start + st::walletUsernameSparkleLeftBottom, size * 0.75, 0.45 },
		{ end + st::walletUsernameSparkleRightTop, size, 0.45 },
		{ start + st::walletUsernameSparkleLeftMiddle, size, 0.85 },
		{ end + st::walletUsernameSparkleRightBottom, size * 5. / 6., 0.85 },
		{ start + st::walletUsernameSparkleLeftTop, size * 0.75, 0.85 },
		{ end + st::walletUsernameSparkleRightMiddle, size * 0.75, 0.85 },
	} };
	auto bounds = QRectF();
	for (const auto &sparkle : sparkles) {
		const auto half = sparkle.size / 2.;
		bounds |= QRectF(
			sparkle.center.x() - half,
			sparkle.center.y() - half,
			sparkle.size,
			sparkle.size);
	}
	return {
		.image = std::move(result),
		.sparkles = sparkles,
		.sparklesRect = bounds.toAlignedRect(),
	};
}

[[nodiscard]] const QPainterPath &SparklePath() {
	static const auto result = [] {
		auto path = QPainterPath();
		path.moveTo(0., -1.);
		path.cubicTo(0.1, -2. / 3., 2. / 3., -0.1, 1., 0.);
		path.cubicTo(2. / 3., 0.1, 0.1, 2. / 3., 0., 1.);
		path.cubicTo(-0.1, 2. / 3., -2. / 3., 0.1, -1., 0.);
		path.cubicTo(-2. / 3., -0.1, -0.1, -2. / 3., 0., -1.);
		path.closeSubpath();
		return path;
	}();
	return result;
}

void PaintSparkles(
		QPainter &p,
		const std::array<Sparkle, kSparkleCount> &sparkles,
		bool animated) {
	auto hq = PainterHighQualityEnabler(p);
	p.setPen(Qt::NoPen);
	p.setBrush(QColor(255, 255, 255));
	const auto &path = SparklePath();
	const auto fraction = animated
		? (float64(crl::now() % kSparklePeriod) / kSparklePeriod)
		: 0.;
	for (auto i = 0; i != kSparkleCount; ++i) {
		const auto &sparkle = sparkles[i];
		const auto phase = fraction + float64(i) / kSparkleCount;
		const auto dip = animated
			? ((1. - std::cos(2. * M_PI * phase)) / 2.)
			: 0.;
		const auto scale = (sparkle.size / 2.) * (1. - kSparkleShrink * dip);
		p.save();
		p.translate(sparkle.center);
		p.scale(scale, scale);
		p.setOpacity(sparkle.opacity * (1. - kSparkleDim * dip));
		p.drawPath(path);
		p.restore();
	}
}

[[nodiscard]] base::unique_qptr<Ui::RpWidget> MakeAssignedPill(
		not_null<Ui::RpWidget*> cover,
		not_null<PeerData*> peer,
		QColor bg,
		Fn<void()> clicked) {
	auto result = base::make_unique_q<Ui::AbstractButton>(cover.get());
	const auto raw = result.get();
	raw->setClickedCallback(std::move(clicked));
	raw->setAccessibleName(tr::lng_wallet_collectible_linked_to(
		tr::now,
		lt_name,
		peer->name()));
	const auto userpic = Ui::CreateChild<Ui::UserpicButton>(
		raw,
		peer,
		st::walletUsernamePillUserpic,
		Ui::PeerUserpicShape::Circle);
	userpic->setAttribute(Qt::WA_TransparentForMouseEvents);
	const auto label = Ui::CreateChild<Ui::FlatLabel>(
		raw,
		tr::lng_wallet_collectible_linked_to(
			lt_name,
			Info::Profile::NameValue(peer) | rpl::map(tr::bold),
			tr::marked),
		st::walletUsernamePillLabel);
	label->setAttribute(Qt::WA_TransparentForMouseEvents);
	label->setTextColorOverride(QColor(255, 255, 255));
	const auto padding = st::walletUsernamePillPadding;
	const auto left = padding.left()
		+ userpic->width()
		+ st::walletUsernamePillSkip;
	const auto height = padding.top() + userpic->height() + padding.bottom();
	label->naturalWidthValue() | rpl::on_next([=](int natural) {
		const auto outer = st::boxWideWidth;
		const auto width = std::min(
			outer - 2 * st::uniqueGiftBottom,
			left + natural + padding.right());
		raw->setGeometry(
			(outer - width) / 2,
			st::walletUsernamePillTop,
			width,
			height);
		userpic->moveToLeft(padding.left(), padding.top(), width);
		label->resizeToWidth(width - left - padding.right());
		label->moveToLeft(
			left,
			(height - st::walletUsernamePillLabel.style.font->height) / 2,
			width);
	}, raw->lifetime());
	raw->paintRequest() | rpl::on_next([=] {
		auto p = QPainter(raw);
		auto hq = PainterHighQualityEnabler(p);
		const auto radius = height / 2.;
		p.setPen(Qt::NoPen);
		p.setBrush(bg);
		p.setOpacity(0.5);
		p.drawRoundedRect(raw->rect(), radius, radius);
	}, raw->lifetime());
	raw->show();
	return result;
}

} // namespace

void FillCollectibleUsernameMenu(
		not_null<Ui::PopupMenu*> menu,
		std::shared_ptr<Main::SessionShow> show,
		std::shared_ptr<CollectibleMedia> media,
		const Gram::NftItem &item,
		Fn<void()> open) {
	const auto owned = OwnedByWallet(&show->session(), item);
	if (owned && open) {
		menu->addAction(
			tr::lng_wallet_collectible_link_to(tr::now),
			std::move(open),
			&st::menuIconUsername);
	}
	const auto link = UsernameLink(item);
	menu->addAction(tr::lng_context_copy_link(tr::now), [=] {
		CopyUsernameLink(show, link);
	}, &st::menuIconLink);
	menu->addAction(tr::lng_chat_link_share(tr::now), [=] {
		FastShareLink(show, link);
	}, &st::menuIconShare);
	if (owned) {
		const auto address = item.address;
		menu->addAction(tr::lng_gift_transfer_button(tr::now), [=] {
			ShowCollectibleTransfer(show, media, address);
		}, &st::menuIconReplace);
	}
}

void CollectibleUsernameBox(
		not_null<Ui::GenericBox*> box,
		std::shared_ptr<Main::SessionShow> show,
		std::shared_ptr<CollectibleMedia> media,
		const Gram::NftItem &item,
		const QString &sellUrl,
		const MTPfragment_CollectibleInfo &info) {
	box->setStyle(st::giveawayGiftCodeBox);
	box->setWidth(st::boxWideWidth);
	box->setNoContentMargin(true);

	const auto &data = info.data();
	const auto backdrop = CollectibleBackdrop(data);
	const auto owned = OwnedByWallet(&show->session(), item);
	const auto link = UsernameLink(item);
	const auto address = item.address;
	const auto copy = [=] {
		CopyUsernameLink(show, link);
	};
	const auto transfer = [=] {
		ShowCollectibleTransfer(show, media, address);
	};

	const auto content = box->verticalLayout();
	const auto width = st::boxWideWidth;
	const auto patternHeight = st::walletUsernameCoverHeight;
	const auto cover = content->add(object_ptr<Ui::FixedHeightWidget>(
		content,
		owned ? CoverFullHeight() : patternHeight));
	struct CoverState {
		PreparedCover prepared;
		base::unique_qptr<Ui::RpWidget> pill;
		Ui::Animations::Basic animation;
		int idleTicks = 0;
	};
	const auto coverState = cover->lifetime().make_state<CoverState>();
	coverState->animation.init([=] {
		if (++coverState->idleTicks >= kSparkleIdleLimit) {
			coverState->animation.stop();
			return;
		}
		cover->update(coverState->prepared.sparklesRect);
	});
	cover->paintRequest() | rpl::on_next([=] {
		auto p = QPainter(cover);
		p.drawImage(0, 0, coverState->prepared.image);
		const auto animated = !anim::Disabled();
		PaintSparkles(p, coverState->prepared.sparkles, animated);
		if (!animated) {
			coverState->animation.stop();
		} else {
			coverState->idleTicks = 0;
			if (!coverState->animation.animating()) {
				coverState->animation.start();
			}
		}
	}, cover->lifetime());

	const auto name = '@' + item.key;
	const auto title = Ui::CreateChild<Ui::FlatLabel>(cover, name);
	title->setOpacity(0.);
	title->setAttribute(Qt::WA_TransparentForMouseEvents);
	const auto subtitle = Ui::CreateChild<Ui::FlatLabel>(
		cover,
		tr::lng_wallet_collectible_username(),
		st::uniqueGiftSubtitle);
	subtitle->setTextColorOverride(backdrop.textColor);
	subtitle->setAttribute(Qt::WA_TransparentForMouseEvents);
	const auto inset = st::uniqueGiftBottom;
	subtitle->resizeToWidth(width - 2 * inset);

	const auto update = [=](PeerData *peer) {
		const auto shift = peer ? st::walletUsernamePillShift : 0;
		coverState->prepared = PrepareCover(name, backdrop, shift);
		subtitle->moveToLeft(
			inset,
			st::walletUsernameSubtitleTop - shift,
			width);
		const auto nameHeight = st::walletUsernameNameFont->height;
		title->setGeometry(
			st::walletUsernameNameSkip,
			st::walletUsernameNameCenter - shift - nameHeight / 2,
			width - 2 * st::walletUsernameNameSkip,
			nameHeight);
		if (peer) {
			coverState->pill = MakeAssignedPill(
				cover,
				peer,
				backdrop.patternColor,
				[=] { OpenPeerChat(show, box, peer); });
		} else {
			coverState->pill = nullptr;
		}
		cover->update();
	};

	Ui::AddSkip(content, st::defaultVerticalListSkip * 2);
	const auto table = AddDetailsTableFrame(content);
	const auto owner = qs(data.vowner_address().value_or_empty());
	if (!owner.isEmpty()) {
		if (ParseAddress(owner)) {
			Ui::AddTableRow(
				table,
				tr::lng_gift_unique_owner(),
				AddressValueLabel(
					table,
					show,
					owner,
					&st::walletAlternatingAddressLabel));
		} else {
			Ui::AddTableRow(
				table,
				tr::lng_gift_unique_owner(),
				rpl::single(tr::marked(owner)));
		}
	}
	Ui::AddTableRow(
		table,
		tr::lng_wallet_collectible_purchased(),
		rpl::single(tr::marked(langDayOfMonthFull(
			base::unixtime::parse(data.vpurchase_date().v).date()))));
	Ui::AddTableRow(
		table,
		tr::lng_wallet_collectible_bought_for(),
		rpl::single(Ui::FormatCollectiblePrice({
			.entity = item.key,
			.cryptoAmount = data.vcrypto_amount().v,
			.amount = data.vamount().v,
			.cryptoCurrency = qs(data.vcrypto_currency()),
			.currency = qs(data.vcurrency()),
		})));
	Ui::AddSkip(content);

	auto actions = std::vector<Ui::UniqueGiftCoverAction>();
	auto open = Fn<void()>();
	if (owned) {
		auto assignment = AddUsernameAssignedLine(
			box,
			show,
			item.key,
			address,
			data,
			backdrop);
		std::move(assignment.peer) | rpl::on_next(update, cover->lifetime());
		open = assignment.open;
		actions.push_back({
			.text = tr::lng_gift_transfer_button(),
			.icon = rpl::single(&st::menuIconReplace),
			.callback = transfer,
		});
		actions.push_back({
			.text = tr::lng_wallet_collectible_link_to(),
			.icon = rpl::single(&st::walletUsernameAssignIcon),
			.callback = std::move(assignment.open),
		});
		actions.push_back({
			.text = tr::lng_gift_transfer_sell(),
			.icon = rpl::single(&st::menuIconTagSell),
			.callback = [url = sellUrl] { UrlClickHandler::Open(url); },
		});
	} else {
		update(nullptr);
	}
	const auto fillMenu = [=, item = item](not_null<Ui::PopupMenu*> menu) {
		FillCollectibleUsernameMenu(menu, show, media, item, open);
	};
	::Settings::AddUniqueCloseMoreButton(box, {}, fillMenu);
	const auto row = Ui::CreateUniqueGiftCoverActions(
		cover,
		std::move(actions),
		[color = backdrop.patternColor] { return color; },
		[color = backdrop.textColor] { return color; });
	if (row) {
		row->resizeToWidth(width);
		row->moveToLeft(0, patternHeight - st::uniqueAttributeTop, width);
	}

	box->addButton(tr::lng_collectible_username_copy(), copy);
}

void CollectibleUsernameInfoBox(
		not_null<Ui::GenericBox*> box,
		std::shared_ptr<Main::SessionShow> show,
		const QString &username,
		const MTPfragment_CollectibleInfo &info) {
	CollectibleUsernameBox(
		box,
		std::move(show),
		nullptr,
		Gram::NftItem{
			.key = username,
			.kind = Gram::NftKind::TelegramUsername,
		},
		QString(),
		info);
}

void ShowCollectibleUsernameTargets(
		not_null<QObject*> guard,
		std::shared_ptr<Main::SessionShow> show,
		const Gram::NftItem &item,
		const MTPfragment_CollectibleInfo &info) {
	if (!OwnedByWallet(&show->session(), item)) {
		return;
	}
	const auto &data = info.data();
	ShowUsernameTargets(
		guard,
		std::move(show),
		item.key,
		item.address,
		data,
		CollectibleBackdrop(data));
}

} // namespace Wallet
