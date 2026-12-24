/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "wallet/wallet_collectible_username_assign.h"

#include "api/api_user_names.h"
#include "apiwrap.h"
#include "base/weak_ptr.h"
#include "base/weak_qptr.h"
#include "boxes/filters/edit_filter_links.h"
#include "boxes/gift_onchain_offer_box.h"
#include "boxes/peer_list_box.h"
#include "boxes/peers/edit_peer_usernames_list.h"
#include "boxes/star_gift_onchain_signing.h"
#include "boxes/transfer_gift_box.h"
#include "data/data_channel.h"
#include "data/data_peer_values.h"
#include "data/data_session.h"
#include "data/data_star_gift.h"
#include "data/data_user.h"
#include "gram/gram_boc.h"
#include "history/history_item_helpers.h"
#include "info/profile/info_profile_values.h"
#include "lang/lang_hardcoded.h"
#include "lang/lang_keys.h"
#include "main/session/session_show.h"
#include "main/main_session.h"
#include "mtproto/mtproto_response.h"
#include "ui/boxes/confirm_box.h"
#include "ui/controls/userpic_button.h"
#include "ui/layers/generic_box.h"
#include "ui/text/text_utilities.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/labels.h"
#include "ui/wrap/slide_wrap.h"
#include "wallet/wallet_address.h"
#include "wallet/wallet_collectible_record.h"
#include "wallet/wallet_content.h"
#include "wallet/wallet_key_protection.h"
#include "wallet/wallet_row_address_chips.h"
#include "wallet/wallet_session.h"
#include "wallet/wallet_session_served.h"
#include "wallet/wallet_session_username_payments.h"

#include "styles/style_boxes.h"
#include "styles/style_chat.h"
#include "styles/style_credits.h"
#include "styles/style_giveaway.h"
#include "styles/style_layers.h"
#include "styles/style_premium.h"
#include "styles/style_wallet.h"

namespace Wallet {
namespace {

struct State {
	std::shared_ptr<Main::SessionShow> show;
	QString username;
	QString nft;
	Data::UniqueGiftBackdrop backdrop;
	bool botAllowed = false;
	bool wallet = false;

	std::vector<not_null<ChannelData*>> channels;
	std::vector<not_null<ChannelData*>> groups;
	std::vector<not_null<ChannelData*>> located;
	std::vector<not_null<UserData*>> bots;
	rpl::variable<PeerData*> holder;

	std::optional<MTP::Error> error;
	int loading = 0;
	bool ready = false;
	bool failed = false;
	bool prefetch = false;
	bool openPending = false;
	bool submitting = false;

	rpl::lifetime lifetime;
};

struct LinkTerms {
	QString username;
	QString nft;
	TransferWalletIdentity identity;
	ServedOperation operation;
};

class ProfileRow final : public PeerListRow {
public:
	explicit ProfileRow(not_null<PeerData*> peer);

	QString generateName() override;

};

class WalletRow final : public PeerListRow {
public:
	explicit WalletRow(const QString &address);

	void setCurrent(bool current);

	QString generateName() override;
	QString generateShortName() override;
	PaintRoundImageCallback generatePaintUserpicCallback(
		bool forceRound) override;
	void paintStatusText(
		QPainter &p,
		const style::PeerListItem &st,
		int x,
		int y,
		int availableWidth,
		int outerWidth,
		bool selected) override;

private:
	const std::optional<AddressChips> _chips;
	bool _current = false;

};

class TargetsController final : public PeerListController {
public:
	TargetsController(
		std::shared_ptr<State> state,
		Fn<void(PeerData*)> choose);

	Main::Session &session() const override;
	void prepare() override;
	void rowClicked(not_null<PeerListRow*> row) override;

private:
	[[nodiscard]] bool listed(not_null<PeerListRow*> row) const;
	void refreshStatus(not_null<PeerListRow*> row, PeerData *holder);

	const std::shared_ptr<State> _state;
	const not_null<Main::Session*> _session;
	const Fn<void(PeerData*)> _choose;

};

class UsernameLink final : public base::has_weak_ptr {
public:
	UsernameLink(
		not_null<Ui::GenericBox*> box,
		std::shared_ptr<Main::SessionShow> show,
		LinkTerms terms);

	[[nodiscard]] rpl::producer<std::optional<int64>> feeValue() const;
	[[nodiscard]] rpl::producer<bool> busyValue() const;
	[[nodiscard]] rpl::producer<bool> sendingValue() const;
	[[nodiscard]] rpl::producer<bool> pressedValue() const;
	[[nodiscard]] rpl::producer<bool> insufficientValue() const;

	void start();
	void press();

private:
	[[nodiscard]] bool current() const;
	[[nodiscard]] SendError refusal() const;
	[[nodiscard]] bool usable();
	[[nodiscard]] Fn<void()> completion() const;
	void refused(SendError error);
	void duplicate();

	const std::shared_ptr<Main::SessionShow> _show;
	const not_null<Main::Session*> _session;
	const base::weak_ptr<Main::Session> _weakSession;
	const not_null<Session*> _wallet;
	const LinkTerms _terms;
	rpl::variable<bool> _pressed = false;
	rpl::variable<bool> _insufficient = false;
	Ui::OnchainSigning _signing;
	rpl::lifetime _lifetime;

};

ProfileRow::ProfileRow(not_null<PeerData*> peer) : PeerListRow(peer) {
	setSkipPeerBadge(true);
}

QString ProfileRow::generateName() {
	return tr::lng_wallet_collectible_your_profile(tr::now);
}

WalletRow::WalletRow(const QString &address)
: PeerListRow(Data::FakePeerIdForJustName(u"my-wallet"_q).value)
, _chips(AddressChips::FromAddress(address)) {
	setCustomStatus(tr::lng_wallet_collectible_linked(tr::now), true);
}

void WalletRow::setCurrent(bool current) {
	_current = current;
}

QString WalletRow::generateName() {
	return tr::lng_wallet_collectible_your_wallet(tr::now);
}

QString WalletRow::generateShortName() {
	return generateName();
}

PaintRoundImageCallback WalletRow::generatePaintUserpicCallback(
		bool forceRound) {
	return [](QPainter &p, int x, int y, int outerWidth, int size) {
		PaintGiftMoveUserpic(
			p,
			x,
			y,
			outerWidth,
			size,
			st::giftMoveToWalletUserpic);
	};
}

void WalletRow::paintStatusText(
		QPainter &p,
		const style::PeerListItem &st,
		int x,
		int y,
		int availableWidth,
		int outerWidth,
		bool selected) {
	if (_current) {
		PeerListRow::paintStatusText(
			p,
			st,
			x,
			y,
			availableWidth,
			outerWidth,
			selected);
	} else if (_chips) {
		const auto height = st::walletRowTitleLabel.style.font->height;
		const auto top = y + (st::contactsStatusFont->height - height) / 2;
		_chips->paint(
			p,
			style::rtlrect(x, top, availableWidth, height, outerWidth));
	}
}

TargetsController::TargetsController(
	std::shared_ptr<State> state,
	Fn<void(PeerData*)> choose)
: _state(std::move(state))
, _session(&_state->show->session())
, _choose(std::move(choose)) {
}

Main::Session &TargetsController::session() const {
	return *_session;
}

void TargetsController::prepare() {
	delegate()->peerListAppendRow(
		std::make_unique<ProfileRow>(_session->user()));
	delegate()->peerListAppendRow(
		std::make_unique<WalletRow>(_session->wallet().addressFriendly()));
	const auto append = [&](const auto &list, const QString &section) {
		for (const auto &peer : list) {
			auto row = std::make_unique<PeerListRow>(peer);
			row->setSection(section);
			delegate()->peerListAppendRow(std::move(row));
		}
	};
	append(_state->channels, tr::lng_filters_type_channels(tr::now));
	append(_state->groups, tr::lng_filters_type_groups(tr::now));
	append(_state->bots, tr::lng_filters_type_bots(tr::now));
	delegate()->peerListSetShowSectionHeaders(true);
	delegate()->peerListRefreshRows();

	_state->holder.value(
	) | rpl::on_next([=](PeerData *holder) {
		auto removed = false;
		for (auto i = delegate()->peerListFullRowsCount(); i != 0;) {
			const auto row = delegate()->peerListRowAt(--i);
			if (listed(row)) {
				refreshStatus(row, holder);
				delegate()->peerListUpdateRow(row);
			} else {
				delegate()->peerListRemoveRow(row);
				removed = true;
			}
		}
		if (removed) {
			delegate()->peerListRefreshRows();
		}
	}, lifetime());
}

bool TargetsController::listed(not_null<PeerListRow*> row) const {
	const auto channel = row->special()
		? nullptr
		: row->peer()->asChannel();
	return !channel
		|| ranges::contains(_state->channels, not_null(channel))
		|| ranges::contains(_state->groups, not_null(channel));
}

void TargetsController::refreshStatus(
		not_null<PeerListRow*> row,
		PeerData *holder) {
	if (row->special()) {
		static_cast<WalletRow*>(row.get())->setCurrent(_state->wallet);
		return;
	}
	const auto peer = row->peer();
	const auto user = peer->asUser();
	const auto current = (peer.get() == holder);
	const auto status = current
		? tr::lng_wallet_collectible_linked(tr::now)
		: peer->isSelf()
		? peer->name()
		: user
		? Data::BotStatusText(user)
		: FilterChatStatusText(peer);
	if (status.isEmpty()) {
		row->clearCustomStatus();
	} else {
		row->setCustomStatus(status, current);
	}
}

void TargetsController::rowClicked(not_null<PeerListRow*> row) {
	_choose(row->special() ? nullptr : row->peer().get());
}

[[nodiscard]] UserData *AsBot(PeerData *peer) {
	const auto user = peer ? peer->asUser() : nullptr;
	return (user && !user->isSelf()) ? user : nullptr;
}

[[nodiscard]] bool CanActivate(not_null<PeerData*> peer) {
	const auto user = peer->asUser();
	return !user
		|| user->isSelf()
		|| (user->botInfo && user->botInfo->canEditInformation);
}

void Release(const std::weak_ptr<State> &weak) {
	if (const auto strong = weak.lock()) {
		strong->submitting = false;
	}
}

void MoveHolder(
		const std::shared_ptr<State> &state,
		PeerData *from,
		not_null<PeerData*> to) {
	if (const auto channel = from ? from->asChannel() : nullptr) {
		if (!channel->isPublic()
			&& !ranges::contains(state->located, not_null(channel))) {
			auto &list = channel->isMegagroup()
				? state->groups
				: state->channels;
			list.erase(
				ranges::remove(list, not_null(channel)),
				end(list));
		}
	}
	state->holder = to.get();
}

void ShowAssignError(
		const std::shared_ptr<Main::SessionShow> &show,
		PeerData *to,
		const MTP::Error &error) {
	if (MTP::IgnoreError(error)) {
		return;
	}
	using Error = ::Api::Usernames::Error;
	const auto &type = error.type();
	const auto wallet = !to || AsBot(to);
	if (to && type == u"USERNAMES_ACTIVE_TOO_MUCH"_q) {
		ShowUsernameToggleError(show, Error::TooMuch);
	} else if (MTP::IsFloodError(error)) {
		ShowUsernameToggleError(show, Error::Flood);
	} else if (wallet && type == u"COLLECTIBLE_NFT_NOT_OWNED"_q) {
		show->showToast(tr::lng_wallet_collectible_not_owned(tr::now));
	} else if (wallet && type == u"WALLET_UNAVAILABLE"_q) {
		show->showToast(tr::lng_wallet_unavailable(tr::now));
	} else {
		MTP::ShowErrorFallback(show, error);
	}
}

[[nodiscard]] rpl::producer<TextWithEntities> TargetName(
		not_null<PeerData*> peer) {
	return (peer->isSelf()
		? tr::lng_wallet_collectible_your_profile()
		: Info::Profile::NameValue(peer)) | rpl::map(tr::bold);
}

[[nodiscard]] rpl::producer<TextWithEntities> ReassignText(
		const QString &username,
		PeerData *from,
		bool wallet,
		not_null<PeerData*> to) {
	auto name = rpl::single(tr::bold('@' + username));
	return from
		? (wallet
			? tr::lng_wallet_collectible_relink_both
			: tr::lng_wallet_collectible_relink_peer)(
				lt_username,
				std::move(name),
				lt_from,
				TargetName(from),
				lt_name,
				TargetName(to),
				tr::marked)
		: (wallet
			? tr::lng_wallet_collectible_relink_wallet
			: tr::lng_wallet_collectible_relink_none)(
				lt_username,
				std::move(name),
				lt_name,
				TargetName(to),
				tr::marked);
}

[[nodiscard]] object_ptr<Ui::RpWidget> CreateReassignPictures(
		not_null<Ui::RpWidget*> parent,
		const Data::UniqueGiftBackdrop &backdrop,
		PeerData *to) {
	const auto &button = st::boostReplaceUserpic;
	const auto size = button.size.width();
	const auto skip = st::boostReplaceUserpicsSkip;
	auto result = object_ptr<Ui::FixedHeightWidget>(
		parent,
		button.size.height());
	const auto raw = result.data();
	const auto left = [=] {
		return (raw->width() - 2 * size - skip) / 2;
	};
	if (to) {
		const auto userpic = Ui::CreateChild<Ui::UserpicButton>(
			raw,
			to,
			button);
		userpic->setAttribute(Qt::WA_TransparentForMouseEvents);
		raw->widthValue() | rpl::on_next([=] {
			userpic->moveToLeft(left() + size + skip, 0);
		}, userpic->lifetime());
	}
	const auto top = backdrop.centerColor;
	const auto bottom = backdrop.edgeColor;
	raw->paintRequest() | rpl::on_next([=] {
		auto p = QPainter(raw);
		const auto outer = raw->width();
		const auto x = left();
		PaintGiftMoveUserpic(
			p,
			x,
			0,
			outer,
			size,
			st::walletUsernameAssignAt,
			top,
			bottom);

		const auto arrow = st::boostReplaceArrow.size();
		st::boostReplaceArrow.paint(
			p,
			x + size + (skip - arrow.width()) / 2,
			(size - arrow.height()) / 2,
			outer);
		if (!to) {
			PaintGiftMoveUserpic(
				p,
				x + size + skip,
				0,
				outer,
				size,
				st::giftMoveToWalletUserpic);
		}
	}, raw->lifetime());
	return result;
}

void AddAssignHeader(
		not_null<Ui::GenericBox*> box,
		const Data::UniqueGiftBackdrop &backdrop,
		PeerData *to,
		rpl::producer<QString> title) {
	box->addRow(
		CreateReassignPictures(box, backdrop, to),
		st::boxRowPadding + st::boostReplaceUserpicsPadding);
	box->addRow(object_ptr<Ui::FlatLabel>(
		box,
		std::move(title),
		st::boxTitle));
	box->addSkip(st::defaultVerticalListSkip);
}

[[nodiscard]] QMargins TextPadding() {
	const auto &padding = st::boxPadding;
	return QMargins(padding.left(), 0, padding.right(), padding.bottom());
}

[[nodiscard]] QString BotPendingText(const QString &username) {
	return tr::lng_wallet_collectible_bot_pending(
		tr::now,
		lt_username,
		'@' + username);
}

UsernameLink::UsernameLink(
	not_null<Ui::GenericBox*> box,
	std::shared_ptr<Main::SessionShow> show,
	LinkTerms terms)
: _show(std::move(show))
, _session(&_show->session())
, _weakSession(base::make_weak(_session))
, _wallet(&_session->wallet())
, _terms(std::move(terms))
, _signing({
	.box = box,
	.show = _show,
	.order = Ui::OnchainSigningOrder::ConfirmFee,
	.route = Ui::OnchainSigningRoute::InBox,
	.wait = Ui::OnchainSigningWait::Confirmation,
	.current = [=] { return current(); },
	.usable = [=](Ui::OnchainSigningCheck) { return usable(); },
	.signable = [=] { return (refusal() == SendError::None); },
	.error = tr::lng_wallet_send_error_failed,
	.transfer = (_terms.operation.usernamePayment
		? u"the username payment"_q
		: u"the username link"_q),
	.refused = [=](SendError error) { refused(error); },
	.duplicate = [=] { duplicate(); },
	.uncertain = [=] {
		_signing.closeWithToast(_terms.operation.usernamePayment
			? BotPendingText(_terms.username)
			: tr::lng_wallet_collectible_link_pending(tr::now));
	},
	.completion = [=] { return completion(); },
	.closing = [] {},
}) {
}

rpl::producer<std::optional<int64>> UsernameLink::feeValue() const {
	return _signing.feeValue();
}

rpl::producer<bool> UsernameLink::busyValue() const {
	return _signing.busyValue();
}

rpl::producer<bool> UsernameLink::sendingValue() const {
	return _signing.sendingValue();
}

rpl::producer<bool> UsernameLink::pressedValue() const {
	return _pressed.value();
}

rpl::producer<bool> UsernameLink::insufficientValue() const {
	return _insufficient.value();
}

void UsernameLink::start() {
	const auto value = _terms.operation.messages.front().value;
	_insufficient = (value > _wallet->balanceNano());
	_signing.feeValue(
	) | rpl::filter([](const std::optional<int64> &fee) {
		return fee.has_value();
	}) | rpl::on_next([=] {
		_insufficient = false;
	}, _lifetime);
	_signing.busyValue(
	) | rpl::filter(!rpl::mappers::_1) | rpl::on_next([=] {
		_pressed = false;
	}, _lifetime);
	_wallet->balanceNanoValue(
	) | rpl::skip(1) | rpl::filter([=] {
		return _insufficient.current();
	}) | rpl::on_next([=] {
		_signing.confirm();
	}, _lifetime);
	_signing.start();
	crl::on_main(this, [=] {
		_signing.quote(_terms.operation);
	});
}

void UsernameLink::press() {
	if (_insufficient.current()) {
		return;
	}
	const auto weak = base::make_weak(this);
	_signing.confirm();
	if (weak) {
		_pressed = _signing.busy();
	}
}

bool UsernameLink::current() const {
	return _weakSession
		&& _show->valid()
		&& (&_show->session() == _session);
}

SendError UsernameLink::refusal() const {
	const auto identity = _wallet->transferWalletIdentity();
	if (!identity) {
		return SendError::WalletNotReady;
	} else if (!SameTransferSigner(*identity, _terms.identity)) {
		return SendError::KeyChanged;
	}
	const auto held = [&](const CollectibleRecord &record) {
		return SameRawAddress(record.address, _terms.nft)
			&& SameUsername(record.key, _terms.username)
			&& SameRawAddress(record.realOwner, _terms.identity.address);
	};
	return ranges::any_of(_wallet->collectibles(), held)
		? SendError::None
		: SendError::CollectibleUnavailable;
}

bool UsernameLink::usable() {
	if (!current()) {
		_signing.close();
		return false;
	}
	const auto &payment = _terms.operation.usernamePayment;
	auto &payments = _wallet->usernamePayments();
	if (payment && !payments.payable(*payment)) {
		if (payments.permitted(_terms.username)) {
			_signing.close();
		} else {
			_signing.closeWithToast(BotPendingText(_terms.username));
		}
		return false;
	}
	const auto refusal = this->refusal();
	if (refusal != SendError::None) {
		_signing.refused(refusal);
		return false;
	}
	return true;
}

Fn<void()> UsernameLink::completion() const {
	const auto text = _terms.operation.usernamePayment
		? BotPendingText(_terms.username)
		: tr::lng_wallet_connect_request_sent(tr::now);
	return [text, show = _show, session = _weakSession] {
		if (session
			&& show->valid()
			&& (&show->session() == session.get())) {
			show->showToast(text);
		}
	};
}

void UsernameLink::refused(SendError error) {
	const auto text = SendErrorText(error, 0);
	const auto shortfall = (error == SendError::InsufficientBalance)
		|| (error == SendError::InsufficientFees);
	if (text.isEmpty()) {
		_signing.close();
	} else if (shortfall && current()) {
		_insufficient = true;
	} else {
		_signing.closeWithToast(text);
	}
}

void UsernameLink::duplicate() {
	LOG(("Wallet Error: the username transfer for %1 was already sent."
		).arg(_terms.username));
	_signing.close();
}

void LinkBox(
		not_null<Ui::GenericBox*> box,
		std::shared_ptr<Main::SessionShow> show,
		Data::UniqueGiftBackdrop backdrop,
		LinkTerms terms) {
	const auto &payment = terms.operation.usernamePayment;
	const auto bot = payment ? payment->bot.get() : nullptr;
	AddAssignHeader(
		box,
		backdrop,
		bot,
		(bot
			? tr::lng_payment_confirm_title
			: tr::lng_wallet_collectible_link_wallet_title)());
	const auto name = tr::bold('@' + terms.username);
	const auto amount = PrepareGramAmountText(
		terms.operation.messages.front().value);
	box->addRow(
		object_ptr<Ui::FlatLabel>(
			box,
			(bot
				? tr::lng_wallet_collectible_link_bot_text(
					lt_amount,
					rpl::single(tr::bold(amount)),
					lt_username,
					rpl::single(name),
					lt_name,
					Info::Profile::NameValue(bot) | rpl::map(tr::bold),
					tr::marked)
				: tr::lng_wallet_collectible_link_wallet_text(
					lt_username,
					rpl::single(name),
					lt_amount,
					rpl::single(tr::bold(amount)),
					tr::marked)),
			st::boxLabel),
		TextPadding());
	const auto session = &show->session();
	const auto link = box->lifetime().make_state<UsernameLink>(
		box,
		std::move(show),
		std::move(terms));
	const auto fee = AddGiftOnchainFeeLine(
		box,
		link->feeValue() | rpl::filter_optional());
	fee->toggleOn(link->feeValue(
	) | rpl::map([](const std::optional<int64> &value) {
		return value.has_value();
	}));
	const auto insufficient = AddGiftOnchainInsufficientBlock(box, session);
	insufficient->toggleOn(link->insufficientValue());
	insufficient->finishAnimating();
	const auto press = crl::guard(link, [=] {
		link->press();
	});
	const auto confirm = box->addButton(
		(bot
			? tr::lng_payments_pay_amount(lt_amount, rpl::single(amount))
			: tr::lng_wallet_collectible_link_button()),
		press).data();
	const auto cancel = box->addButton(tr::lng_cancel(), [=] {
		box->closeBox();
	}).data();
	AddGiftOnchainBusySpinner(confirm, link->pressedValue());
	rpl::combine(
		link->busyValue(),
		link->insufficientValue(),
		link->pressedValue(),
		rpl::single(rpl::empty) | rpl::then(style::PaletteChanged())
	) | rpl::on_next([=](
			bool busy,
			bool insufficient,
			bool pressed,
			rpl::empty_value) {
		const auto disabled = busy || insufficient;
		confirm->setDisabled(disabled);
		confirm->setTextFgOverride(pressed
			? std::make_optional(QColor(Qt::transparent))
			: disabled
			? std::make_optional(st::windowSubTextFg->c)
			: std::optional<QColor>());
	}, confirm->lifetime());
	link->sendingValue() | rpl::on_next([=](bool sending) {
		cancel->setVisible(!sending);
	}, cancel->lifetime());
	SubmitBoxOnEnter(box, press);
	link->start();
}

[[nodiscard]] std::optional<ServedOperation> LinkOperation(
		const std::shared_ptr<State> &state,
		const QString &wallet,
		const std::optional<UsernamePayment> &payment,
		const MTPDfragment_assignUsernameResultWallet &data) {
	const auto address = qs(data.vnft_address());
	const auto destination = ParseAddress(address);
	const auto amount = int64(data.vamount().v);
	const auto &payload = data.vpayload().v;
	const auto body = QString::fromLatin1(payload.toBase64());
	const auto expected = payment
		? (payload.isEmpty() || Gram::AllowsUsernameFee(body))
		: SameRawAddress(Gram::DnsWalletAddress(body), wallet);
	if (!destination
		|| destination->testnet
		|| (!payment && !SameRawAddress(destination->raw, state->nft))
		|| amount <= 0
		|| !expected) {
		return std::nullopt;
	}
	return ServedOperation{
		.messages = { ServedMessage{
			.destination = payment ? address : destination->raw,
			.value = amount,
			.body = payload,
		} },
		.usernamePayment = payment,
	};
}

void ReviewLink(
		const std::shared_ptr<State> &state,
		const std::optional<UsernamePayment> &payment,
		const MTPDfragment_assignUsernameResultWallet &data) {
	const auto &show = state->show;
	const auto identity = show->session().wallet().transferWalletIdentity();
	if (!identity) {
		show->showToast(SendErrorText(SendError::WalletNotReady, 0));
		return;
	}
	auto operation = LinkOperation(state, identity->address, payment, data);
	if (!operation) {
		LOG(("API Error: fragment.assignUsername answered "
			"a wallet %1 that does not match %2."
			).arg(payment ? u"payment"_q : u"link"_q, state->username));
		show->showToast(Lang::Hard::ServerError());
		return;
	}
	show->showBox(Box(LinkBox, show, state->backdrop, LinkTerms{
		.username = state->username,
		.nft = state->nft,
		.identity = *identity,
		.operation = std::move(*operation),
	}));
}

void ReviewPayment(
		const std::shared_ptr<State> &state,
		not_null<UserData*> bot,
		const MTPfragment_AssignUsernameResult &result) {
	const auto username = state->username;
	auto &payments = bot->session().wallet().usernamePayments();
	const auto review = [=](bool repeat) {
		ReviewLink(
			state,
			UsernamePayment{
				.username = username,
				.bot = bot,
				.repeat = repeat,
			},
			result.c_fragment_assignUsernameResultWallet());
	};
	if (payments.unclear(username)) {
		state->show->showBox(Ui::MakeConfirmBox({
			.text = tr::lng_wallet_collectible_link_bot_retry(
				lt_username,
				rpl::single(tr::bold('@' + username)),
				tr::marked),
			.confirmed = [=](Fn<void()> close) {
				close();
				review(true);
			},
			.confirmText = tr::lng_wallet_collectible_reassign_proceed(),
		}));
	} else if (payments.pending(username)) {
		state->show->showToast(BotPendingText(username));
	} else {
		review(false);
	}
}

void Submit(
		base::weak_qptr<Ui::GenericBox> picker,
		const std::shared_ptr<State> &state,
		PeerData *from,
		PeerData *to) {
	if (state->submitting || (to && !CanActivate(to))) {
		return;
	}
	const auto show = state->show;
	const auto username = state->username;
	const auto botAllowed = state->botAllowed;
	const auto payments = &show->session().wallet().usernamePayments();
	if (to && !payments->startAssign(username)) {
		return;
	}
	state->submitting = true;
	const auto weak = std::weak_ptr<State>(state);
	const auto live = [=] {
		const auto strong = picker.get();
		return strong && strong->isBoxShown() && show->valid();
	};
	const auto finish = [=] {
		if (to) {
			payments->finishAssign(username);
		}
		Release(weak);
	};
	using Flag = MTPfragment_AssignUsername::Flag;
	show->session().api().request(MTPfragment_AssignUsername(
		MTP_flags(to ? Flag::f_peer : Flag()),
		to ? to->input() : MTP_inputPeerEmpty(),
		MTP_string(username)
	)).done([=](const MTPfragment_AssignUsernameResult &result) {
		const auto type = result.type();
		if (!to) {
			finish();
			const auto strong = weak.lock();
			if (!strong || !live()) {
				return;
			} else if (type != mtpc_fragment_assignUsernameResultWallet) {
				show->showToast(Lang::Hard::ServerError());
			} else {
				ReviewLink(
					strong,
					std::nullopt,
					result.c_fragment_assignUsernameResultWallet());
			}
			return;
		}
		if (type != mtpc_fragment_assignUsernameResultAssigned) {
			finish();
			const auto bot = AsBot(to);
			const auto strong = weak.lock();
			if (!bot || botAllowed || payments->permitted(username)) {
				show->showToast(Lang::Hard::ServerError());
			} else if (strong && live()) {
				ReviewPayment(strong, bot, result);
			} else if (payments->pending(username)) {
				show->showToast(BotPendingText(username));
			}
			return;
		}
		payments->applyAssigned(username, from, to);
		if (const auto strong = weak.lock()) {
			MoveHolder(strong, from, to);
		}
		finish();
	}).fail([=](const MTP::Error &error) {
		finish();
		if (to || live()) {
			ShowAssignError(show, to, error);
		}
	}).handleAllErrors().send();
}

void ReassignBox(
		not_null<Ui::GenericBox*> box,
		base::weak_qptr<Ui::GenericBox> picker,
		std::shared_ptr<State> state,
		PeerData *from,
		not_null<PeerData*> to) {
	AddAssignHeader(
		box,
		state->backdrop,
		to,
		tr::lng_wallet_collectible_relink_title());
	Ui::ConfirmBox(box, {
		.text = ReassignText(state->username, from, state->wallet, to),
		.confirmed = [=](Fn<void()> close) {
			Submit(picker, state, from, to);
			close();
		},
		.confirmText = tr::lng_wallet_collectible_reassign_proceed(),
		.labelPadding = TextPadding(),
	});
	state->holder.changes(
	) | rpl::on_next([=] {
		box->closeBox();
	}, box->lifetime());
}

void ChooseTarget(
		not_null<Ui::GenericBox*> box,
		const std::shared_ptr<State> &state,
		PeerData *target) {
	const auto from = state->holder.current();
	const auto current = target ? (target == from) : state->wallet;
	if (state->submitting || current) {
		return;
	} else if (target) {
		state->show->showBox(Box(
			ReassignBox,
			base::make_weak(box),
			state,
			from,
			not_null(target)));
	} else {
		Submit(base::make_weak(box), state, nullptr, nullptr);
	}
}

void TargetsBox(
		not_null<Ui::GenericBox*> box,
		std::shared_ptr<State> state) {
	box->setStyle(st::giveawayGiftCodeBox);
	box->setWidth(st::boxWideWidth);
	box->setMaxHeight(st::boxMaxListHeight);
	box->setTitle(tr::lng_wallet_collectible_link_username_to());

	auto &lifetime = box->lifetime();
	const auto delegate = lifetime.make_state<
		PeerListContentDelegateSimple
	>();
	const auto controller = lifetime.make_state<TargetsController>(
		state,
		[=](PeerData *target) { ChooseTarget(box, state, target); });
	const auto content = box->addRow(
		object_ptr<PeerListContent>(box, controller),
		style::margins());
	delegate->setContent(content);
	controller->setDelegate(delegate);
	box->addButton(tr::lng_close(), [=] {
		box->closeBox();
	});
}

void ShowTargetsBox(const std::shared_ptr<State> &state) {
	state->show->showBox(Box(TargetsBox, state));
}

void ApplyChannelList(
		const std::shared_ptr<State> &state,
		const MTPVector<MTPChat> &chats) {
	const auto session = &state->show->session();
	for (const auto &chat : chats.v) {
		if (chat.type() != mtpc_channel) {
			continue;
		}
		const auto &data = chat.c_channel();
		const auto channel = session->data().processChat(chat)->asChannel();
		if (channel->isMegagroup()) {
			state->groups.push_back(channel);
		} else {
			state->channels.push_back(channel);
		}
		if (data.is_has_geo()) {
			state->located.push_back(channel);
		}
	}
}

void ApplyChannels(
		const std::shared_ptr<State> &state,
		const MTPmessages_Chats &result) {
	result.match([&](const MTPDmessages_chats &data) {
		ApplyChannelList(state, data.vchats());
	}, [&](const MTPDmessages_chatsSlice &data) {
		if (data.vcount().v > data.vchats().v.size()) {
			state->failed = true;
		} else {
			ApplyChannelList(state, data.vchats());
		}
	});
}

void ApplyBots(
		const std::shared_ptr<State> &state,
		const MTPVector<MTPUser> &result) {
	const auto session = &state->show->session();
	for (const auto &user : result.v) {
		if (user.type() != mtpc_user) {
			continue;
		}
		const auto bot = session->data().processUser(user);
		if (bot->botInfo && bot->botInfo->canEditInformation) {
			state->bots.push_back(bot);
		}
	}
}

void FinishLoad(const std::shared_ptr<State> &state) {
	if (--state->loading > 0) {
		return;
	}
	const auto open = base::take(state->openPending);
	if (!state->failed) {
		state->ready = true;
		if (state->prefetch) {
			state->show->session().wallet().usernamePayments().refresh(
				state->username,
				state->botAllowed,
				state->holder.current());
		}
		if (open) {
			ShowTargetsBox(state);
		}
	} else if (open && state->error) {
		MTP::ShowErrorFallback(state->show, *state->error);
	} else if (open) {
		state->show->showToast(Lang::Hard::ServerError());
	}
}

void Load(
		not_null<QObject*> guard,
		const std::shared_ptr<State> &state) {
	if (state->loading) {
		return;
	}
	state->loading = 2;
	state->prefetch = !state->openPending;
	state->failed = false;
	state->error = std::nullopt;
	state->channels.clear();
	state->groups.clear();
	state->located.clear();
	state->bots.clear();

	const auto fail = crl::guard(guard, [=](const MTP::Error &error) {
		state->failed = true;
		if (!state->error) {
			state->error = error;
		}
		FinishLoad(state);
	});
	auto &api = state->show->session().api();
	api.request(MTPchannels_GetAdminedPublicChannels(
		MTP_flags(0)
	)).done(crl::guard(guard, [=](const MTPmessages_Chats &result) {
		ApplyChannels(state, result);
		FinishLoad(state);
	})).fail(fail).send();
	api.request(MTPbots_GetAdminedBots(
	)).done(crl::guard(guard, [=](const MTPVector<MTPUser> &result) {
		ApplyBots(state, result);
		FinishLoad(state);
	})).fail(fail).send();
}

[[nodiscard]] std::shared_ptr<State> MakeState(
		std::shared_ptr<Main::SessionShow> show,
		const QString &username,
		const QString &nft,
		const MTPDfragment_collectibleInfo &data,
		const Data::UniqueGiftBackdrop &backdrop) {
	const auto state = std::make_shared<State>(State{
		.show = std::move(show),
		.username = username,
		.nft = nft,
		.backdrop = backdrop,
		.botAllowed = data.is_bot_allowed(),
		.wallet = data.is_is_assigned_to_my_wallet(),
	});
	if (const auto assigned = data.vassigned_to()) {
		const auto owner = &state->show->session().data();
		owner->processUsers(data.vusers());
		owner->processChats(data.vchats());
		const auto peer = owner->peer(peerFromMTP(*assigned));
		if (peer->isMinimalLoaded()) {
			state->holder = peer.get();
		}
	}
	const auto weak = std::weak_ptr<State>(state);
	state->show->session().wallet().usernamePayments().results(
	) | rpl::filter([=](const UsernameAssignResult &data) {
		return SameUsername(data.username, username);
	}) | rpl::on_next([=](const UsernameAssignResult &data) {
		if (const auto strong = weak.lock()) {
			if (data.error) {
				ShowAssignError(strong->show, data.to, *data.error);
			} else {
				MoveHolder(strong, strong->holder.current(), data.to);
			}
		}
	}, state->lifetime);
	return state;
}

} // namespace

UsernameAssignment AddUsernameAssignedLine(
		not_null<Ui::GenericBox*> box,
		std::shared_ptr<Main::SessionShow> show,
		const QString &username,
		const QString &nft,
		const MTPDfragment_collectibleInfo &data,
		const Data::UniqueGiftBackdrop &backdrop) {
	const auto state = MakeState(
		std::move(show),
		username,
		nft,
		data,
		backdrop);
	Load(box, state);
	const auto open = [=] {
		if (state->ready) {
			ShowTargetsBox(state);
		} else {
			state->openPending = true;
			Load(box, state);
		}
	};

	if (state->wallet) {
		auto text = state->holder.value(
		) | rpl::map([](PeerData *peer) {
			auto name = tr::lng_wallet_collectible_your_wallet(
			) | rpl::map([](const QString &text) {
				return tr::link(tr::marked(text).append(' ').append(
					Ui::Text::IconEmoji(&st::textMoreIconEmoji)));
			});
			return (peer
				? tr::lng_wallet_collectible_also_linked_to
				: tr::lng_wallet_collectible_linked_to)(
					lt_name,
					std::move(name),
					tr::marked);
		}) | rpl::flatten_latest();
		const auto line = box->addRow(
			object_ptr<Ui::FlatLabel>(
				box,
				std::move(text),
				st::creditsBoxAboutDivider),
			(st::boxRowPadding
				+ QMargins(0, 0, 0, st::defaultVerticalListSkip)),
			style::al_top);
		line->setClickHandlerFilter([=](const auto &...) {
			open();
			return false;
		});
	}
	return { .open = open, .peer = state->holder.value() };
}

void ShowUsernameTargets(
		not_null<QObject*> guard,
		std::shared_ptr<Main::SessionShow> show,
		const QString &username,
		const QString &nft,
		const MTPDfragment_collectibleInfo &data,
		const Data::UniqueGiftBackdrop &backdrop) {
	const auto state = MakeState(
		std::move(show),
		username,
		nft,
		data,
		backdrop);
	state->openPending = true;
	Load(guard, state);
}

} // namespace Wallet
