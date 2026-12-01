/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "wallet/wallet_staking_amount.h"

#include "base/timer_rpl.h"
#include "base/unixtime.h"
#include "boxes/star_gift_onchain_signing.h"
#include "history/history_item_helpers.h"
#include "lang/lang_keys.h"
#include "main/session/session_show.h"
#include "main/main_session.h"
#include "mtproto/mtproto_response.h"
#include "ui/controls/ton_common.h"
#include "ui/layers/generic_box.h"
#include "ui/text/format_values.h"
#include "ui/text/text_utilities.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/labels.h"
#include "ui/wrap/slide_wrap.h"
#include "ui/wrap/vertical_layout.h"
#include "ui/painter.h"
#include "wallet/wallet_amount_field.h"
#include "wallet/wallet_content.h"
#include "wallet/wallet_fiat.h"
#include "wallet/wallet_session.h"
#include "wallet/wallet_session_served.h"
#include "wallet/wallet_staking.h"
#include "styles/style_giveaway.h"
#include "styles/style_layers.h"
#include "styles/style_wallet.h"

namespace Wallet {
namespace {

constexpr auto kReturnTick = crl::time(1000);
constexpr auto kHourSeconds = TimeId(3600);

class StakingPress final : public base::has_weak_ptr {
public:
	StakingPress(
		not_null<Ui::GenericBox*> box,
		std::shared_ptr<Main::SessionShow> show,
		StakingKind kind,
		Fn<bool()> offered,
		Fn<void()> accepted);
	~StakingPress();

	[[nodiscard]] rpl::producer<bool> busyValue() const;

	void start();
	void press(int64 amountNano, bool all);

private:
	[[nodiscard]] bool current() const;
	[[nodiscard]] SendError walletRefusal() const;
	[[nodiscard]] bool usable();
	[[nodiscard]] bool signable() const;
	void answered(const ServedOperation &operation);
	void failed(const MTP::Error &error);
	void refused(SendError error);
	void duplicate();
	void toast(const QString &text);

	const std::shared_ptr<Main::SessionShow> _show;
	const not_null<Main::Session*> _session;
	const base::weak_ptr<Main::Session> _weakSession;
	const not_null<Session*> _wallet;
	const StakingKind _kind = StakingKind::Stake;
	const Fn<bool()> _offered;
	const Fn<void()> _accepted;
	std::optional<TransferWalletIdentity> _identity;
	rpl::variable<bool> _busy = false;
	rpl::lifetime _request;
	Ui::OnchainSigning _signing;

};

[[nodiscard]] QString TransferName(StakingKind kind) {
	return (kind == StakingKind::Stake)
		? u"the staking deposit"_q
		: u"the staking withdrawal"_q;
}

[[nodiscard]] QString StakingErrorText(const QString &type) {
	const auto phrases = base::flat_map<QString, tr::phrase<>>{
		{
			u"WALLET_STAKE_AMOUNT_TOO_SMALL"_q,
			tr::lng_wallet_staking_error_stake_small,
		},
		{
			u"WALLET_UNSTAKE_AMOUNT_TOO_SMALL"_q,
			tr::lng_wallet_staking_error_unstake_small,
		},
		{ u"WALLET_STAKING_NOTHING"_q, tr::lng_wallet_staking_error_nothing },
		{
			u"WALLET_STAKING_DEPOSITS_CLOSED"_q,
			tr::lng_wallet_staking_error_closed,
		},
		{
			u"WALLET_STAKING_POOL_HALTED"_q,
			tr::lng_wallet_staking_error_halted,
		},
		{
			u"WALLET_STAKING_POOL_UNREACHABLE"_q,
			tr::lng_wallet_staking_error_unreachable,
		},
		{ u"WALLET_CREATING"_q, tr::lng_wallet_staking_error_creating },
		{ u"WALLET_UNAVAILABLE"_q, tr::lng_wallet_unavailable },
		{
			u"WALLET_STAKING_DISABLED"_q,
			tr::lng_wallet_staking_error_disabled,
		},
	};
	const auto i = phrases.find(type);
	return (i != end(phrases))
		? i->second(tr::now)
		: tr::lng_wallet_send_error_failed(tr::now);
}

StakingPress::StakingPress(
	not_null<Ui::GenericBox*> box,
	std::shared_ptr<Main::SessionShow> show,
	StakingKind kind,
	Fn<bool()> offered,
	Fn<void()> accepted)
: _show(std::move(show))
, _session(&_show->session())
, _weakSession(base::make_weak(_session))
, _wallet(&_session->wallet())
, _kind(kind)
, _offered(std::move(offered))
, _accepted(std::move(accepted))
, _signing({
	.box = box,
	.show = _show,
	.order = Ui::OnchainSigningOrder::SamePress,
	.route = Ui::OnchainSigningRoute::InBox,
	.wait = Ui::OnchainSigningWait::Estimate,
	.current = [=] { return current(); },
	.usable = [=](Ui::OnchainSigningCheck) { return usable(); },
	.signable = [=] { return signable(); },
	.error = tr::lng_wallet_send_error_failed,
	.subject = TransferName(kind),
	.transfer = TransferName(kind),
	.refused = [=](SendError error) { refused(error); },
	.dismissed = [=] { _busy = false; },
	.duplicate = [=] { duplicate(); },
	.completion = [=] { return _accepted; },
	.closing = [=] { _request.destroy(); },
}) {
}

StakingPress::~StakingPress() {
	_signing.closing();
}

rpl::producer<bool> StakingPress::busyValue() const {
	return _busy.value();
}

void StakingPress::start() {
	_signing.start();
}

void StakingPress::press(int64 amountNano, bool all) {
	if (_busy.current()) {
		return;
	} else if (!current()) {
		_signing.close();
		return;
	}
	_identity = _wallet->transferWalletIdentity();
	if (!_identity) {
		toast(SendErrorText(SendError::WalletNotReady, 0));
		return;
	}
	_busy = true;
	_signing.stop();
	_request = _wallet->requestStakingTransfer(
		_kind,
		amountNano,
		all,
		crl::guard(this, [=](ServedOperation operation) {
			answered(operation);
		}),
		crl::guard(this, [=](const MTP::Error &error) {
			failed(error);
		}));
}

bool StakingPress::current() const {
	return _weakSession
		&& _show->valid()
		&& (&_show->session() == _session);
}

SendError StakingPress::walletRefusal() const {
	const auto identity = _wallet->transferWalletIdentity();
	if (!identity) {
		return SendError::WalletNotReady;
	} else if (!SameTransferSigner(*identity, *_identity)) {
		return SendError::KeyChanged;
	}
	return SendError::None;
}

bool StakingPress::usable() {
	if (!current()) {
		_signing.close();
		return false;
	}
	const auto refusal = walletRefusal();
	if (refusal != SendError::None) {
		_signing.refused(refusal);
		return false;
	}
	return true;
}

bool StakingPress::signable() const {
	return (walletRefusal() == SendError::None) && _offered();
}

void StakingPress::answered(const ServedOperation &operation) {
	_request.release();
	_signing.sign(operation);
}

void StakingPress::failed(const MTP::Error &error) {
	_request.release();
	_busy = false;
	if (!MTP::IgnoreError(error)) {
		toast(StakingErrorText(error.type()));
	}
}

void StakingPress::refused(SendError error) {
	const auto text = SendErrorText(error, 0);
	_busy = false;
	toast(text.isEmpty() ? tr::lng_wallet_send_error_failed(tr::now) : text);
}

void StakingPress::duplicate() {
	LOG(("Wallet Error: %1 was already sent.").arg(TransferName(_kind)));
	_signing.close();
}

void StakingPress::toast(const QString &text) {
	if (current()) {
		_show->showToast(text);
	}
}

[[nodiscard]] bool Pressable(
		StakingKind kind,
		int64 amount,
		int64 limit,
		bool all) {
	const auto minimum = (kind == StakingKind::Stake)
		? kStakeGasNano
		: int64(0);
	return (amount > minimum) && (all || amount <= limit);
}

[[nodiscard]] bool ReturnsInParts(
		int64 amount,
		const std::optional<StakingInfo> &info) {
	return info && (amount > info->availableNano);
}

[[nodiscard]] rpl::producer<QString> EarnTitle(
		rpl::producer<int64> amount,
		rpl::producer<std::optional<StakingInfo>> info) {
	return rpl::combine(
		std::move(amount),
		std::move(info)
	) | rpl::map([](int64 amount, const std::optional<StakingInfo> &info) {
		const auto apr = info ? info->apr : 0.;
		const auto yearly = StakingYearlyNano(amount, apr);
		return yearly
			? tr::lng_wallet_staking_earn_amount(
				lt_amount,
				rpl::single(StakingGrams(*yearly)))
			: tr::lng_wallet_staking_earn(
				lt_rate,
				rpl::single(StakingRate(apr)));
	}) | rpl::flatten_latest();
}

[[nodiscard]] rpl::producer<TextWithEntities> EarnText(
		rpl::producer<std::optional<StakingInfo>> info) {
	return tr::lng_wallet_staking_earn_text(
		lt_rate,
		std::move(info) | rpl::map([](
				const std::optional<StakingInfo> &info) {
			return tr::marked(StakingRate(info ? info->apr : 0.));
		}),
		tr::marked);
}

[[nodiscard]] rpl::producer<TextWithEntities> ReturnPartsText(
		rpl::producer<int64> amount,
		rpl::producer<std::optional<StakingInfo>> info) {
	auto available = rpl::duplicate(info) | rpl::map([](
			const std::optional<StakingInfo> &info) {
		return PrepareGramAmountText(info ? info->availableNano : 0);
	});
	auto rest = rpl::combine(
		std::move(amount),
		rpl::duplicate(info)
	) | rpl::map([](int64 amount, const std::optional<StakingInfo> &info) {
		const auto available = info ? info->availableNano : 0;
		return PrepareGramAmountText(std::max(amount - available, int64(0)));
	});
	auto time = rpl::combine(
		std::move(info),
		rpl::single(rpl::empty) | rpl::then(base::timer_each(kReturnTick))
	) | rpl::map([](
			const std::optional<StakingInfo> &info,
			rpl::empty_value) {
		const auto closes = info ? info->roundClosesAt : TimeId();
		const auto left = std::max(closes - base::unixtime::now(), 0);
		return Ui::FormatMuteFor((left < kHourSeconds)
			? std::min(left, kHourSeconds - 60)
			: left);
	}) | rpl::distinct_until_changed();
	return rpl::combine(
		tr::lng_wallet_staking_return_part_now(
			lt_amount,
			std::move(available)),
		tr::lng_wallet_staking_return_part_later(
			lt_amount,
			std::move(rest),
			lt_time,
			std::move(time))
	) | rpl::map([](const QString &now, const QString &later) {
		return tr::marked(now + QChar('\n') + later);
	});
}

[[nodiscard]] rpl::producer<QString> GasNoteText(
		rpl::producer<int64> amount,
		rpl::producer<bool> all) {
	return rpl::combine(
		std::move(amount),
		std::move(all)
	) | rpl::map([](int64 amount, bool all) {
		if (all) {
			return tr::lng_wallet_staking_gas_all();
		} else if (amount <= kStakeGasNano) {
			return tr::lng_wallet_staking_gas_minimum();
		}
		return tr::lng_wallet_staking_gas_amount(
			lt_amount,
			rpl::single(StakingGrams(amount - kStakeGasNano)));
	}) | rpl::flatten_latest();
}

[[nodiscard]] rpl::producer<TextWithEntities> FooterText(
		StakingKind kind,
		int64 amount,
		bool busy) {
	const auto stake = (kind == StakingKind::Stake);
	if (busy) {
		return rpl::single(tr::marked());
	} else if (amount <= 0) {
		return (stake
			? tr::lng_wallet_staking_stake
			: tr::lng_wallet_staking_unstake)(tr::marked);
	}
	auto mark = Ui::Text::IconEmoji(&st::walletCardViewSendIcon);
	mark.append(Ui::FormatTonAmount(amount).full);
	return (stake
		? tr::lng_wallet_staking_stake_amount
		: tr::lng_wallet_staking_unstake_amount)(
			lt_amount,
			rpl::single(std::move(mark)),
			tr::marked);
}

void AddStakingAmountCard(
		not_null<Ui::VerticalLayout*> container,
		const style::icon &glyph,
		rpl::producer<QString> title,
		rpl::producer<TextWithEntities> text,
		Fn<void()> about) {
	const auto card = container->add(
		object_ptr<Ui::RpWidget>(container),
		style::margins(
			st::boxRowPadding.left(),
			st::walletSendUserCardTopSkip,
			st::boxRowPadding.right(),
			0),
		style::al_justify);
	const auto photo = st::walletSendUserCardPhoto;
	const auto icon = CreateStakingIcon(card, photo, glyph);
	const auto titleLabel = Ui::CreateChild<Ui::FlatLabel>(
		card,
		std::move(title),
		st::walletStakingCardTitle);
	const auto textLabel = Ui::CreateChild<Ui::FlatLabel>(
		card,
		std::move(text),
		st::walletStakingCardText);
	for (const auto label : { titleLabel, textLabel }) {
		label->setAttribute(Qt::WA_TransparentForMouseEvents);
	}
	const auto button = Ui::CreateChild<Ui::IconButton>(
		card,
		st::walletSendUserCardAbout);
	button->setClickedCallback(std::move(about));

	card->paintRequest() | rpl::on_next([=] {
		auto p = QPainter(card);
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		p.setBrush(st::windowBgOver);
		p.drawRoundedRect(
			card->rect(),
			st::walletSendUserCardRadius,
			st::walletSendUserCardRadius);
	}, card->lifetime());

	const auto updateGeometry = [=] {
		const auto &padding = st::walletSendUserCardPadding;
		const auto width = card->width();
		const auto left = padding.left()
			+ photo
			+ st::walletSendUserCardPhotoSkip;
		const auto available = width
			- left
			- padding.right()
			- button->width()
			- st::walletSendUserCardAboutSkip;
		if (available <= 0) {
			return;
		}
		titleLabel->resizeToWidth(available);
		textLabel->resizeToWidth(available);
		const auto skip = st::walletRowSkip;
		const auto block = titleLabel->height() + skip + textLabel->height();
		const auto height = padding.top()
			+ std::max(photo, block)
			+ padding.bottom();
		const auto top = (height - block) / 2;
		titleLabel->moveToLeft(left, top, width);
		textLabel->moveToLeft(left, top + titleLabel->height() + skip, width);
		icon->moveToLeft(padding.left(), (height - photo) / 2, width);
		button->moveToRight(
			padding.right(),
			(height - button->height()) / 2,
			width);
		card->resize(width, height);
	};
	card->widthValue(
	) | rpl::on_next(updateGeometry, card->lifetime());
	rpl::merge(
		titleLabel->heightValue(),
		textLabel->heightValue()
	) | rpl::on_next(updateGeometry, card->lifetime());
}

} // namespace

bool StakingAmountOffered(
		const std::optional<StakingInfo> &info,
		StakingKind kind) {
	if (!info || info->halted) {
		return false;
	}
	return (kind == StakingKind::Stake)
		? !info->depositsClosed
		: (info->stakedNano > 0);
}

void StakingAmountBox(
		not_null<Ui::GenericBox*> box,
		StakingAmountArgs &&args) {
	struct State {
		rpl::variable<std::optional<StakingInfo>> info;
		rpl::variable<FiatRate> rate;
		rpl::variable<int64> limit = 0;
		rpl::variable<int64> amount = 0;
		rpl::variable<bool> all = false;
		rpl::variable<bool> busy = false;
		bool filling = false;
	};
	const auto kind = args.kind;
	const auto stake = (kind == StakingKind::Stake);
	const auto session = &args.show->session();
	const auto state = box->lifetime().make_state<State>();
	state->info = std::move(args.info);
	state->rate = FiatRateValue(session);
	if (stake) {
		state->limit = session->wallet().balanceNanoValue();
	} else {
		state->limit = state->info.value(
		) | rpl::map([](const std::optional<StakingInfo> &info) {
			return info ? info->stakedNano : int64(0);
		});
	}
	const auto press = box->lifetime().make_state<StakingPress>(
		box,
		args.show,
		kind,
		[=] { return StakingAmountOffered(state->info.current(), kind); },
		std::move(args.accepted));
	state->busy = press->busyValue();

	box->setWidth(st::boxWideWidth);
	box->setStyle(st::giveawayGiftCodeBox);
	box->setTitle(stake
		? tr::lng_wallet_staking_stake_title()
		: tr::lng_wallet_staking_unstake_title());
	box->addTopButton(st::boxTitleClose, [=] { box->closeBox(); });

	const auto inner = box->verticalLayout();
	if (stake) {
		AddStakingAmountCard(
			inner,
			st::walletStakingIcon,
			EarnTitle(state->amount.value(), state->info.value()),
			EarnText(state->info.value()),
			std::move(args.about));
	} else {
		auto parts = rpl::combine(
			state->amount.value(),
			state->info.value()
		) | rpl::map([](int64 amount, const std::optional<StakingInfo> &info) {
			return ReturnsInParts(amount, info);
		}) | rpl::distinct_until_changed();
		auto title = rpl::duplicate(parts) | rpl::map([](bool parts) {
			return parts
				? tr::lng_wallet_staking_return_parts()
				: tr::lng_wallet_staking_return_now_title();
		}) | rpl::flatten_latest();
		AddStakingAmountCard(
			inner,
			st::walletUnstakeIcon,
			std::move(title),
			std::move(parts) | rpl::map([=](bool parts) {
				return parts
					? ReturnPartsText(
						state->amount.value(),
						state->info.value())
					: tr::lng_wallet_staking_return_now_text(tr::marked);
			}) | rpl::flatten_latest(),
			std::move(args.about));
	}

	const auto amountField = AddAmountField(
		inner,
		st::walletSendUserCardAmountSkip,
		{
			.separator = Ui::TonAmountSeparator,
			.entryFiat = rpl::single(false),
			.currency = state->rate.value(
			) | rpl::map([](const FiatRate &rate) {
				return rate.currency;
			}) | rpl::distinct_until_changed(),
			.equivalent = rpl::combine(
				state->amount.value(),
				state->rate.value()
			) | rpl::map([](int64 amount, const FiatRate &rate) {
				return GramEquivalentLabel(amount, rate);
			}),
			.equivalentShown = rpl::single(true),
		});
	amountField->changes() | rpl::on_next([=] {
		state->amount = Ui::ParseTonAmountString(
			amountField->getLastText(),
			Ui::TonAmountSeparator()).value_or(0);
		if (!state->filling) {
			state->all = false;
		}
	}, amountField->lifetime());
	state->busy.value() | rpl::on_next([=](bool busy) {
		amountField->setDisabled(busy);
	}, amountField->lifetime());

	const auto fill = [=](int64 limit) {
		state->filling = true;
		amountField->setText(
			Ui::FormatTonAmount(limit, Ui::TonFormatFlag::Simple).full);
		state->filling = false;
		state->all = (state->amount.current() == limit);
	};
	rpl::combine(
		state->limit.value(),
		state->busy.value()
	) | rpl::on_next([=](int64 limit, bool busy) {
		if (!busy
			&& state->all.current()
			&& (state->amount.current() != limit)) {
			fill(limit);
		}
	}, box->lifetime());

	const auto block = inner->add(
		object_ptr<Ui::VerticalLayout>(inner),
		style::margins(
			st::walletSendFieldMargin.left(),
			0,
			st::walletSendFieldMargin.right(),
			st::walletDetailsAmountBottomSkip),
		style::al_justify);
	const auto link = block->add(
		object_ptr<Ui::FlatLabel>(
			block,
			(stake
				? tr::lng_wallet_staking_stake_all
				: tr::lng_wallet_staking_unstake_all)(tr::link),
			st::walletSendUserBalanceLabel),
		style::al_justify);
	link->overrideLinkClickHandler([=] {
		if (!state->busy.current()) {
			fill(state->limit.current());
			amountField->setFocusFast();
		}
	});

	auto over = rpl::combine(
		state->amount.value(),
		state->limit.value(),
		state->all.value()
	) | rpl::map([](int64 amount, int64 limit, bool all) {
		return !all && (amount > limit);
	});
	const auto limitWrap = block->add(
		object_ptr<Ui::SlideWrap<Ui::FlatLabel>>(
			block,
			object_ptr<Ui::FlatLabel>(
				block,
				(stake
					? tr::lng_wallet_send_balance
					: tr::lng_wallet_staking_staked_amount)(
						lt_amount,
						state->limit.value() | rpl::map([](int64 nano) {
							return Ui::FormatTonAmount(nano).full;
						})),
				st::walletSendUserBalanceLabel),
			style::margins(0, st::walletDetailsAmountMinorSkip, 0, 0)),
		style::al_justify);
	limitWrap->toggleOn(
		rpl::duplicate(over) | rpl::map([](bool over) { return !over; }),
		anim::type::instant);
	const auto overWrap = block->add(
		object_ptr<Ui::SlideWrap<Ui::FlatLabel>>(
			block,
			object_ptr<Ui::FlatLabel>(
				block,
				(stake
					? tr::lng_wallet_send_error_insufficient()
					: tr::lng_wallet_staking_error_over_staked()),
				st::walletSendUserErrorLabel),
			style::margins(0, st::walletDetailsAmountMinorSkip, 0, 0)),
		style::al_justify);
	overWrap->entity()->setTryMakeSimilarLines(true);
	overWrap->toggleOn(std::move(over), anim::type::instant);
	if (stake) {
		block->add(
			object_ptr<Ui::FlatLabel>(
				block,
				GasNoteText(state->amount.value(), state->all.value()),
				st::walletSendUserBalanceLabel),
			style::al_justify
		)->setTryMakeSimilarLines(true);
	}

	const auto submit = [=] {
		if (state->busy.current()) {
			return;
		}
		const auto amount = state->amount.current();
		const auto all = state->all.current();
		if (!Pressable(kind, amount, state->limit.current(), all)) {
			amountField->showError();
			return;
		}
		press->press(amount, all);
	};
	const auto button = box->addButton(rpl::single(QString()), submit).data();
	button->setText(rpl::combine(
		state->amount.value(),
		state->busy.value()
	) | rpl::map([=](int64 amount, bool busy) {
		return FooterText(kind, amount, busy);
	}) | rpl::flatten_latest());
	rpl::combine(
		state->amount.value(),
		state->limit.value(),
		state->all.value(),
		state->busy.value()
	) | rpl::on_next([=](int64 amount, int64 limit, bool all, bool busy) {
		const auto pressable = Pressable(kind, amount, limit, all);
		SetButtonDisabledLook(button, !pressable && !busy);
	}, button->lifetime());
	AddBusyFooterSpinner(button, state->busy.value());
	amountField->submits() | rpl::on_next(submit, amountField->lifetime());

	box->setFocusCallback([=] { amountField->setFocusFast(); });
	press->start();

	state->info.value(
	) | rpl::filter([=](const std::optional<StakingInfo> &info) {
		return !StakingAmountOffered(info, kind);
	}) | rpl::take(1) | rpl::on_next([=] {
		box->closeBox();
	}, box->lifetime());
}

} // namespace Wallet
