/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "wallet/wallet_staking.h"

#include "base/timer.h"
#include "base/unixtime.h"
#include "base/weak_ptr.h"
#include "lang/lang_keys.h"
#include "main/session/session_show.h"
#include "main/main_app_config.h"
#include "main/main_session.h"
#include "ui/controls/feature_list.h"
#include "ui/controls/table_rows.h"
#include "ui/controls/ton_common.h"
#include "ui/empty_userpic.h"
#include "ui/layers/generic_box.h"
#include "ui/text/custom_emoji_helper.h"
#include "ui/text/format_values.h"
#include "ui/text/text_utilities.h"
#include "ui/widgets/labels.h"
#include "wallet/wallet_amount_painter.h"
#include "wallet/wallet_content.h"
#include "wallet/wallet_fiat.h"
#include "wallet/wallet_info_island.h"
#include "wallet/wallet_onchain_gift_presentation.h"
#include "wallet/wallet_session.h"
#include "styles/style_giveaway.h"
#include "styles/style_layers.h"
#include "styles/style_wallet.h"

namespace Wallet {

class StakingCountdown final : public base::has_weak_ptr {
public:
	explicit StakingCountdown(not_null<Main::Session*> session);

	[[nodiscard]] const std::optional<StakingInfo> &info() const;
	[[nodiscard]] rpl::producer<std::optional<StakingInfo>> infoValue() const;
	[[nodiscard]] rpl::producer<qint64> secondsValue() const;

private:
	void request();
	void apply(std::optional<StakingInfo> info);
	void invalidate();
	void tick();
	void walletChanged();

	const not_null<Session*> _wallet;
	rpl::variable<std::optional<StakingInfo>> _info;
	rpl::variable<qint64> _seconds = 0;
	base::Timer _timer;
	std::optional<QString> _address;
	bool _enabled = false;
	rpl::lifetime _lifetime;

};

namespace {

constexpr auto kCountdownTick = crl::time(1000);

[[nodiscard]] QString StakingRowText(TransferStaking action) {
	switch (action) {
	case TransferStaking::Deposit:
		return tr::lng_wallet_row_staking_deposit(tr::now);
	case TransferStaking::Withdraw:
		return tr::lng_wallet_row_staking_withdrawal(tr::now);
	case TransferStaking::WithdrawPending:
		return tr::lng_wallet_row_staking_request(tr::now);
	case TransferStaking::None:
		break;
	}
	Unexpected("Action in StakingRowText.");
}

[[nodiscard]] rpl::producer<TextWithEntities> StakingReasonText(
		TransferStaking action) {
	switch (action) {
	case TransferStaking::Deposit:
		return tr::lng_wallet_staking_deposit(tr::marked);
	case TransferStaking::Withdraw:
		return tr::lng_wallet_staking_withdrawal(tr::marked);
	case TransferStaking::WithdrawPending:
		return tr::lng_wallet_staking_request(tr::marked);
	case TransferStaking::None:
		break;
	}
	Unexpected("Action in StakingReasonText.");
}

[[nodiscard]] bool HasPending(const std::optional<StakingInfo> &info) {
	return info && (info->pendingNano > 0);
}

[[nodiscard]] qint64 SecondsLeft(const std::optional<StakingInfo> &info) {
	if (!HasPending(info)) {
		return 0;
	}
	const auto left = qint64(info->roundClosesAt) - base::unixtime::now();
	return std::max(qint64(0), left);
}

[[nodiscard]] bool CardShown(const std::optional<StakingInfo> &info) {
	return info
		&& ((info->stakedNano > 0)
			|| !(info->halted || info->depositsClosed));
}

[[nodiscard]] QString StakingRate(double apr) {
	return QString::number(base::SafeRound(apr * 1000.) / 10.);
}

[[nodiscard]] QString StakingGrams(int64 nanos) {
	const auto digits = Ui::FormatTonAmount(nanos).wholeString
		+ ((nanos % Ui::kNanosInOne) ? GramMinorPart(nanos) : QString());
	if (nanos / Ui::kNanosInOne >= std::numeric_limits<int>::max()) {
		return digits + QChar(' ') + GramTicker();
	}
	return tr::lng_action_gram_transfer_amount(
		tr::now,
		lt_count,
		nanos / float64(Ui::kNanosInOne),
		lt_amount,
		digits);
}

[[nodiscard]] rpl::producer<QString> CardTitle(const StakingInfo &info) {
	return (info.stakedNano > 0)
		? tr::lng_wallet_staking_staked(
			lt_amount,
			rpl::single(StakingGrams(info.stakedNano)))
		: tr::lng_wallet_staking_earn(
			lt_rate,
			rpl::single(StakingRate(info.apr)));
}

[[nodiscard]] rpl::producer<TextWithEntities> CardText(
		const StakingInfo &info) {
	if (info.stakedNano <= 0) {
		return tr::lng_wallet_staking_withdraw_any(tr::marked);
	}
	return tr::lng_wallet_staking_yearly(
		lt_rate,
		rpl::single(StakingRate(info.apr)),
		lt_amount,
		rpl::single(StakingGrams(info.yearlyNano))
	) | rpl::map([](const QString &text) {
		return Ui::Text::Colorized(text);
	});
}

[[nodiscard]] rpl::producer<TextWithEntities> PendingEntryText(
		not_null<StakingCountdown*> countdown,
		TextWithEntities mark) {
	return tr::lng_wallet_staking_pending(
		lt_amount,
		countdown->infoValue(
		) | rpl::filter(HasPending) | rpl::map([=](
				const std::optional<StakingInfo> &info) {
			auto amount = mark;
			amount.append(QChar(' '));
			amount.append(Ui::Text::Colorized(
				Ui::FormatTonAmount(info->pendingNano).full));
			return amount;
		}),
		lt_time,
		countdown->secondsValue() | rpl::map([](qint64 left) {
			return tr::marked(Ui::FormatDurationText(left));
		}),
		tr::marked);
}

void CloseWhenStale(
		not_null<Ui::GenericBox*> box,
		rpl::producer<std::optional<StakingInfo>> info,
		Fn<bool(const std::optional<StakingInfo> &)> stale) {
	std::move(info) | rpl::filter(stale) | rpl::take(1) | rpl::on_next([=] {
		box->closeBox();
	}, box->lifetime());
}

void StakingPendingBox(
		not_null<Ui::GenericBox*> box,
		not_null<Main::Session*> session,
		rpl::producer<std::optional<StakingInfo>> info,
		rpl::producer<qint64> seconds,
		int64 pendingNano) {
	box->setWidth(st::boxWideWidth);
	box->setStyle(st::walletDetailsBox);
	box->setNoContentMargin(true);
	box->setTitle(rpl::single(QString()));

	auto item = TransferItem();
	item.amountNano = pendingNano;
	item.incoming = true;
	AddWalletLottie(box);
	AddDetailsAmountHeader(
		box->verticalLayout(),
		item,
		0,
		st::walletDetailsAmountBottomSkip,
		FiatRateValue(session),
		GramTicker());
	const auto table = AddDetailsTableFrame(box->verticalLayout());
	Ui::AddTableRow(
		table,
		tr::lng_wallet_details_reason(),
		tr::lng_wallet_staking_withdrawal(tr::marked));
	Ui::AddTableRow(
		table,
		tr::lng_wallet_details_status(),
		tr::lng_wallet_staking_pending_status(
			lt_time,
			std::move(seconds) | rpl::map([](qint64 value) {
				return tr::marked(Ui::FormatDurationText(value));
			}),
			tr::marked));

	box->addTopButton(st::boxTitleClose, [=] { box->closeBox(); });
	box->addButton(tr::lng_box_ok(), [=] { box->closeBox(); });
	CloseWhenStale(box, std::move(info), [=](
			const std::optional<StakingInfo> &now) {
		return !now || (now->pendingNano != pendingNano);
	});
}

void GramStakingBox(
		not_null<Ui::GenericBox*> box,
		rpl::producer<std::optional<StakingInfo>> info,
		double apr) {
	box->setWidth(st::boxWideWidth);
	box->setStyle(st::giveawayGiftCodeBox);
	box->setNoContentMargin(true);

	AddWalletLottie(box, st::walletHowLottieMargin);

	const auto features = std::vector<Ui::FeatureListEntry>{
		{
			.icon = st::walletStakingEarnIcon,
			.title = tr::lng_wallet_staking_about_earn_title(tr::now),
			.about = tr::lng_wallet_staking_about_earn_text(
				tr::now,
				lt_rate,
				tr::marked(StakingRate(apr)),
				tr::marked),
			.similarLines = true,
		},
		{
			.icon = st::walletStakingWithdrawIcon,
			.title = tr::lng_wallet_staking_about_withdraw_title(tr::now),
			.about = tr::lng_wallet_staking_about_withdraw_text(
				tr::now,
				tr::marked),
			.similarLines = true,
		},
	};
	AddWalletFeaturesBody(
		box,
		tr::lng_wallet_staking_title(),
		nullptr,
		features,
		tr::lng_wallet_staking_understood());

	CloseWhenStale(box, std::move(info), [=](
			const std::optional<StakingInfo> &now) {
		return !CardShown(now) || (now->stakedNano > 0) || (now->apr != apr);
	});
}

void YourStakeBox(
		not_null<Ui::GenericBox*> box,
		not_null<Main::Session*> session,
		rpl::producer<std::optional<StakingInfo>> info,
		StakingInfo quoted) {
	box->setWidth(st::boxWideWidth);
	box->setStyle(st::walletStakeBox);
	box->setNoContentMargin(true);
	box->setTitle(rpl::single(QString()));

	AddWalletLottie(box);
	box->addRow(
		object_ptr<Ui::FlatLabel>(
			box,
			tr::lng_wallet_staking_your_stake(),
			st::walletPhraseTitleLabel),
		style::margins(
			st::boxRowPadding.left(),
			0,
			st::boxRowPadding.right(),
			st::walletDetailsAmountBottomSkip),
		style::al_top);
	const auto table = AddDetailsTableFrame(box->verticalLayout());
	AddGramValueTableRow(
		table,
		session,
		tr::lng_wallet_staking_staked_label(),
		quoted.stakedNano);
	Ui::AddTableRow(
		table,
		tr::lng_wallet_staking_rate(),
		tr::lng_wallet_staking_rate_value(
			lt_rate,
			rpl::single(tr::marked(StakingRate(quoted.apr))),
			tr::marked));
	box->addSkip(st::walletDetailsAmountBottomSkip);

	box->addTopButton(st::boxTitleClose, [=] { box->closeBox(); });
	CloseWhenStale(box, std::move(info), [=](
			const std::optional<StakingInfo> &now) {
		return !now
			|| (now->stakedNano != quoted.stakedNano)
			|| (now->apr != quoted.apr);
	});
}

void SetupCardContent(
		not_null<InfoIslandEntry*> button,
		not_null<StakingCountdown*> countdown) {
	const auto size = st::walletStakingIconSize;
	const auto icon = Ui::CreateChild<Ui::RpWidget>(button.get());
	icon->resize(size, size);
	icon->setAttribute(Qt::WA_TransparentForMouseEvents);
	const auto userpic = icon->lifetime().make_state<Ui::EmptyUserpic>(
		Ui::EmptyUserpic::BgColors{
			st::historyPeer2UserpicBg,
			st::historyPeer2UserpicBg2,
		},
		QString());
	icon->paintRequest() | rpl::on_next([=] {
		auto p = QPainter(icon);
		userpic->paintCircle(p, 0, 0, size, size);
		st::walletStakingIcon.paintInCenter(p, icon->rect());
	}, icon->lifetime());
	icon->show();

	const auto shown = [=] {
		return countdown->infoValue() | rpl::filter(CardShown);
	};
	const auto title = Ui::CreateChild<Ui::FlatLabel>(
		button.get(),
		shown() | rpl::map([](const std::optional<StakingInfo> &info) {
			return CardTitle(*info);
		}) | rpl::flatten_latest(),
		st::walletStakingCardTitle);
	const auto text = Ui::CreateChild<Ui::FlatLabel>(
		button.get(),
		shown() | rpl::map([](const std::optional<StakingInfo> &info) {
			return CardText(*info);
		}) | rpl::flatten_latest(),
		st::walletStakingCardText);
	for (const auto label : { title, text }) {
		label->setAttribute(Qt::WA_TransparentForMouseEvents);
		label->show();
	}

	const auto updateGeometry = [=] {
		const auto &padding = st::walletIslandRow.padding;
		const auto left = st::walletStakingCardTextLeft;
		const auto width = button->width();
		const auto available = width - left - st::walletIslandLabelRightSkip;
		if (available <= 0) {
			return;
		}
		title->resizeToWidth(available);
		text->resizeToWidth(available);
		const auto skip = st::walletRowSkip;
		const auto block = title->height() + skip + text->height();
		button->setMinimalHeight(block + padding.top() + padding.bottom());
		const auto height = button->height();
		const auto top = (height - block) / 2;
		title->moveToLeft(left, top, width);
		text->moveToLeft(left, top + title->height() + skip, width);
		icon->moveToLeft(
			st::walletStakingIconLeft,
			(height - icon->height()) / 2,
			width);
	};
	button->widthValue(
	) | rpl::on_next(updateGeometry, button->lifetime());
	rpl::merge(
		title->heightValue(),
		text->heightValue()
	) | rpl::on_next(updateGeometry, button->lifetime());
}

} // namespace

StakingCountdown::StakingCountdown(not_null<Main::Session*> session)
: _wallet(&session->wallet())
, _timer([=] { tick(); })
, _address(_wallet->address()) {
	const auto config = &session->appConfig();
	config->value() | rpl::map([=] {
		return config->get<bool>(u"wallet_staking"_q, false);
	}) | rpl::distinct_until_changed() | rpl::on_next([=](bool enabled) {
		_enabled = enabled;
		if (!enabled) {
			invalidate();
		} else if (_address) {
			request();
		}
	}, _lifetime);
	_wallet->transferWalletIdentityChanges(
	) | rpl::on_next([=] {
		walletChanged();
	}, _lifetime);
}

const std::optional<StakingInfo> &StakingCountdown::info() const {
	return _info.current();
}

rpl::producer<std::optional<StakingInfo>> StakingCountdown::infoValue() const {
	return _info.value();
}

rpl::producer<qint64> StakingCountdown::secondsValue() const {
	return _seconds.value();
}

void StakingCountdown::request() {
	_wallet->requestStakingInfo(crl::guard(this, [=](
			std::optional<StakingInfo> info) {
		apply(std::move(info));
	}));
}

void StakingCountdown::apply(std::optional<StakingInfo> info) {
	const auto left = SecondsLeft(info);
	if (left > 0) {
		_timer.callEach(kCountdownTick);
	} else {
		_timer.cancel();
	}
	_info = std::move(info);
	_seconds = left;
}

void StakingCountdown::invalidate() {
	_wallet->cancelStakingInfoRequest();
	apply(std::nullopt);
}

void StakingCountdown::tick() {
	_seconds = SecondsLeft(_info.current());
	if (!_seconds.current()) {
		_timer.cancel();
		request();
	}
}

void StakingCountdown::walletChanged() {
	const auto now = _wallet->address();
	if (std::exchange(_address, now) == now) {
		return;
	}
	invalidate();
	if (now && _enabled) {
		request();
	}
}

bool ShowsStaking(const TransferItem &item) {
	return (item.staking != TransferStaking::None);
}

bool ShowsStakingRequest(const TransferItem &item) {
	return (item.staking == TransferStaking::WithdrawPending);
}

CollectibleRowLook ComputeStakingRowLook(const TransferItem &item) {
	return {
		.service = tr::lng_wallet_staking_title(tr::now),
		.kind = StakingRowText(item.staking),
		.amountNano = item.amountNano,
		.incoming = item.incoming,
		.itemAmount = false,
		.neutral = ShowsStakingRequest(item),
	};
}

void AddStakingDetailsRows(
		not_null<Ui::TableLayout*> table,
		const TransferItem &item) {
	Ui::AddTableRow(
		table,
		tr::lng_wallet_details_reason(),
		StakingReasonText(item.staking));
	if (ShowsStakingRequest(item)
		&& (item.status == TransferItem::Status::Success)) {
		Ui::AddTableRow(
			table,
			tr::lng_wallet_details_status(),
			tr::lng_wallet_staking_request_status(tr::marked));
	}
}

not_null<StakingCountdown*> CreateStakingCountdown(
		not_null<Main::Session*> session,
		rpl::lifetime &lifetime) {
	return lifetime.make_state<StakingCountdown>(session);
}

void AddStakingPendingEntry(
		not_null<InfoIsland*> island,
		std::shared_ptr<Main::SessionShow> show,
		not_null<StakingCountdown*> countdown) {
	auto helper = Ui::Text::CustomEmojiHelper();
	const auto mark = GramMark(helper, st::walletIslandRowLabel.style.font);
	const auto wrap = island->add(
		object_ptr<InfoIslandEntry>(island, nullptr, st::walletIslandRow));
	const auto button = wrap->entity();
	AddRowChevron(button);
	AddIslandRowLabel(
		button,
		PendingEntryText(countdown, mark),
		helper.context());

	button->setClickedCallback([=] {
		const auto &info = countdown->info();
		if (HasPending(info)) {
			show->showBox(Box(
				StakingPendingBox,
				&show->session(),
				countdown->infoValue(),
				countdown->secondsValue(),
				info->pendingNano));
		}
	});

	wrap->toggleOn(
		countdown->infoValue() | rpl::map(HasPending),
		anim::type::normal);
}

void AddStakingCard(
		not_null<Ui::VerticalLayout*> container,
		std::shared_ptr<Main::SessionShow> show,
		not_null<StakingCountdown*> countdown) {
	auto owned = object_ptr<InfoIsland>(container);
	const auto island = owned.data();
	const auto wrap = container->add(
		object_ptr<Ui::SlideWrap<InfoIsland>>(
			container,
			std::move(owned),
			style::margins(0, st::walletSendButtonMargin.top(), 0, 0)));
	const auto button = island->add(
		object_ptr<InfoIslandEntry>(island, nullptr, st::walletIslandRow)
	)->entity();
	AddRowChevron(button);
	SetupCardContent(button, countdown);

	button->setClickedCallback([=] {
		const auto &info = countdown->info();
		if (!CardShown(info)) {
			return;
		} else if (info->stakedNano > 0) {
			show->showBox(Box(
				YourStakeBox,
				&show->session(),
				countdown->infoValue(),
				*info));
		} else {
			show->showBox(Box(
				GramStakingBox,
				countdown->infoValue(),
				info->apr));
		}
	});

	wrap->toggleOn(
		countdown->infoValue() | rpl::map(CardShown),
		anim::type::normal);
}

} // namespace Wallet
