/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "wallet/wallet_collectible_username.h"

#include "api/api_share_themes.h"
#include "base/unixtime.h"
#include "boxes/share_box.h"
#include "boxes/star_gift_cover_box.h"
#include "data/data_star_gift.h"
#include "gram/api/gram_api_nft.h"
#include "lang/lang_keys.h"
#include "main/session/session_show.h"
#include "main/main_session.h"
#include "settings/settings_credits_graphics.h"
#include "ui/boxes/collectible_info_box.h"
#include "ui/controls/table_rows.h"
#include "ui/layers/generic_box.h"
#include "ui/toast/toast.h"
#include "ui/widgets/labels.h"
#include "ui/widgets/popup_menu.h"
#include "ui/wrap/padding_wrap.h"
#include "ui/wrap/table_layout.h"
#include "ui/wrap/vertical_layout.h"
#include "ui/basic_click_handlers.h"
#include "ui/top_background_gradient.h"
#include "ui/vertical_list.h"
#include "wallet/wallet_address.h"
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

[[nodiscard]] Data::UniqueGiftBackdrop DefaultBackdrop() {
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
	const auto mine = session->wallet().address();
	return !item.realOwner.isEmpty()
		&& mine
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

[[nodiscard]] QImage PrepareCover(
		const QString &name,
		const Data::UniqueGiftBackdrop &backdrop) {
	const auto width = st::boxWideWidth;
	const auto height = CoverFullHeight();
	const auto center = st::walletUsernameNameCenter;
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
	const auto top = center - font->height / 2;
	const auto white = QColor(255, 255, 255);
	p.setFont(font);
	p.setPen(white);
	p.drawText(left, top + font->ascent, name);

	const auto &sparklesLeft = st::walletUsernameSparklesLeft;
	sparklesLeft.fill(
		p,
		QRect(
			QPoint(left, center) - st::walletUsernameSparklesLeftShift,
			sparklesLeft.size()),
		white);
	const auto &sparklesRight = st::walletUsernameSparklesRight;
	sparklesRight.fill(
		p,
		QRect(
			(QPoint(left + textWidth, center)
				- st::walletUsernameSparklesRightShift),
			sparklesRight.size()),
		white);
	p.end();

	return result;
}

} // namespace

void FillCollectibleUsernameMenu(
		not_null<Ui::PopupMenu*> menu,
		std::shared_ptr<Main::SessionShow> show,
		std::shared_ptr<CollectibleMedia> media,
		const Gram::NftItem &item) {
	const auto link = UsernameLink(item);
	menu->addAction(tr::lng_context_copy_link(tr::now), [=] {
		CopyUsernameLink(show, link);
	}, &st::menuIconLink);
	menu->addAction(tr::lng_chat_link_share(tr::now), [=] {
		FastShareLink(show, link);
	}, &st::menuIconShare);
	if (OwnedByWallet(&show->session(), item)) {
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
	const auto backdrop = data.vbackdrop()
		? ::Api::FromTL(data.vbackdrop()->data())
		: DefaultBackdrop();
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
	const auto image = PrepareCover('@' + item.key, backdrop);
	cover->paintRequest() | rpl::on_next([=] {
		auto p = QPainter(cover);
		p.drawImage(0, 0, image);
	}, cover->lifetime());

	const auto subtitle = Ui::CreateChild<Ui::FlatLabel>(
		cover,
		tr::lng_wallet_chip_username(),
		st::uniqueGiftSubtitle);
	subtitle->setTextColorOverride(backdrop.textColor);
	subtitle->setAttribute(Qt::WA_TransparentForMouseEvents);
	const auto inset = st::uniqueGiftBottom;
	subtitle->resizeToWidth(width - 2 * inset);
	subtitle->moveToLeft(inset, st::walletUsernameSubtitleTop, width);

	const auto fillMenu = [=, item = item](not_null<Ui::PopupMenu*> menu) {
		FillCollectibleUsernameMenu(menu, show, media, item);
	};
	::Settings::AddUniqueCloseMoreButton(box, {}, fillMenu);

	Ui::AddSkip(content, st::defaultVerticalListSkip * 2);
	const auto table = AddDetailsTableFrame(content);
	const auto owner = item.realOwner.isEmpty()
		? QString()
		: FormatFriendly(item.realOwner, false);
	if (!owner.isEmpty()) {
		Ui::AddTableRow(
			table,
			tr::lng_gift_unique_owner(),
			AddressValueLabel(table, show, owner));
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
			.cryptoAmount = data.vcrypto_amount().v,
			.amount = data.vamount().v,
			.cryptoCurrency = qs(data.vcrypto_currency()),
			.currency = qs(data.vcurrency()),
		})));
	Ui::AddSkip(content);

	auto actions = std::vector<Ui::UniqueGiftCoverAction>();
	if (owned) {
		actions.push_back({
			.text = tr::lng_gift_transfer_button(),
			.icon = rpl::single(&st::menuIconReplace),
			.callback = transfer,
		});
		actions.push_back({
			.text = tr::lng_wallet_collectible_assign(),
			.icon = rpl::single(&st::walletUsernameAssignIcon),
			.callback = AddUsernameAssignedLine(
				box,
				show,
				item.key,
				data.is_bot_allowed(),
				backdrop),
		});
		actions.push_back({
			.text = tr::lng_gift_transfer_sell(),
			.icon = rpl::single(&st::menuIconTagSell),
			.callback = [url = sellUrl] { UrlClickHandler::Open(url); },
		});
	}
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

} // namespace Wallet
