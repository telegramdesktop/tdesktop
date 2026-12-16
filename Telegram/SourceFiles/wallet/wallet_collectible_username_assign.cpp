/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "wallet/wallet_collectible_username_assign.h"

#include "api/api_user_names.h"
#include "apiwrap.h"
#include "boxes/filters/edit_filter_links.h"
#include "boxes/peer_list_box.h"
#include "boxes/peers/edit_peer_usernames_list.h"
#include "boxes/transfer_gift_box.h"
#include "data/data_channel.h"
#include "data/data_peer_values.h"
#include "data/data_session.h"
#include "data/data_star_gift.h"
#include "data/data_user.h"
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
#include "ui/widgets/labels.h"
#include "ui/wrap/slide_wrap.h"
#include "wallet/wallet_row_address_chips.h"
#include "wallet/wallet_session.h"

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
	Data::UniqueGiftBackdrop backdrop;
	bool botAllowed = false;

	std::vector<not_null<ChannelData*>> channels;
	std::vector<not_null<ChannelData*>> groups;
	std::vector<not_null<ChannelData*>> located;
	std::vector<not_null<UserData*>> bots;
	rpl::variable<PeerData*> holder;
	rpl::variable<bool> ready;

	PeerData *found = nullptr;
	std::optional<MTP::Error> error;
	int loading = 0;
	bool failed = false;
	bool openPending = false;
	bool submitting = false;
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

WalletRow::WalletRow(const QString &address)
: PeerListRow(Data::FakePeerIdForJustName(u"my-wallet"_q).value)
, _chips(AddressChips::FromAddress(address)) {
	setCustomStatus(tr::lng_wallet_collectible_assign_current(tr::now), true);
}

void WalletRow::setCurrent(bool current) {
	_current = current;
}

QString WalletRow::generateName() {
	return tr::lng_wallet_collectible_assign_wallet(tr::now);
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
		std::make_unique<PeerListRow>(_session->user()));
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
		static_cast<WalletRow*>(row.get())->setCurrent(!holder);
		return;
	}
	const auto peer = row->peer();
	const auto user = peer->asUser();
	const auto current = (peer.get() == holder);
	const auto status = current
		? tr::lng_wallet_collectible_assign_current(tr::now)
		: peer->isSelf()
		? tr::lng_group_call_join_as_personal(tr::now)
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

[[nodiscard]] bool SameUsername(const QString &a, const QString &b) {
	return (a.compare(b, Qt::CaseInsensitive) == 0);
}

[[nodiscard]] bool ContainsUsername(
		const std::vector<QString> &list,
		const QString &username) {
	return ranges::any_of(list, [&](const QString &name) {
		return SameUsername(name, username);
	});
}

[[nodiscard]] bool HoldsUsername(
		const tl::conditional<MTPVector<MTPUsername>> &usernames,
		const tl::conditional<MTPstring> &single,
		const QString &username) {
	if (usernames) {
		return ranges::any_of(usernames->v, [&](const MTPUsername &entry) {
			return SameUsername(qs(entry.data().vusername()), username);
		});
	}
	return single && SameUsername(qs(*single), username);
}

[[nodiscard]] bool CanActivate(not_null<PeerData*> peer) {
	const auto user = peer->asUser();
	return !user
		|| user->isSelf()
		|| (user->botInfo && user->botInfo->canEditInformation);
}

void RemoveUsername(not_null<PeerData*> peer, const QString &username) {
	const auto &list = peer->usernames();
	if (!ContainsUsername(list, username)) {
		return;
	}
	auto updated = Data::Usernames();
	updated.reserve(list.size());
	for (const auto &name : list) {
		if (!SameUsername(name, username)) {
			updated.push_back({
				.username = name,
				.active = true,
				.editable = peer->isUsernameEditable(name),
			});
		}
	}
	if (const auto user = peer->asUser()) {
		user->setUsernames(updated);
	} else if (const auto channel = peer->asChannel()) {
		channel->setUsernames(updated);
		if (channel->username().isEmpty()) {
			channel->removeFlags(ChannelDataFlag::Username);
		}
	}
}

void Release(const std::weak_ptr<State> &weak) {
	if (const auto strong = weak.lock()) {
		strong->submitting = false;
	}
}

void Activate(
		std::shared_ptr<Main::SessionShow> show,
		std::weak_ptr<State> weak,
		not_null<PeerData*> target,
		const QString &username) {
	if (!CanActivate(target)) {
		Release(weak);
		return;
	}
	const auto session = &target->session();
	session->api().usernames().toggle(
		target,
		username,
		true
	) | rpl::on_error_done([=](::Api::Usernames::Error error) {
		ShowUsernameToggleError(show, error);
		Release(weak);
	}, [=] {
		if (!ContainsUsername(target->usernames(), username)) {
			session->api().reloadFullPeer(target);
		}
		Release(weak);
	}, session->lifetime());
}

void Submit(
		const std::shared_ptr<State> &state,
		PeerData *from,
		PeerData *to) {
	if (state->submitting || (to && !CanActivate(to))) {
		return;
	}
	state->submitting = true;
	const auto show = state->show;
	const auto username = state->username;
	const auto weak = std::weak_ptr<State>(state);
	using Flag = MTPfragment_AssignUsername::Flag;
	show->session().api().request(MTPfragment_AssignUsername(
		MTP_flags(to ? Flag::f_peer : Flag()),
		to ? to->input() : MTP_inputPeerEmpty(),
		MTP_string(username)
	)).done([=](const MTPfragment_AssignUsernameResult &result) {
		if (result.type() != mtpc_fragment_assignUsernameResultAssigned) {
			Release(weak);
			show->showToast(Lang::Hard::ServerError());
			return;
		}
		if (from) {
			RemoveUsername(from, username);
			from->session().api().reloadFullPeer(from);
		}
		if (const auto strong = weak.lock()) {
			if (const auto channel = from ? from->asChannel() : nullptr) {
				if (!channel->isPublic()
					&& !ranges::contains(strong->located, not_null(channel))) {
					auto &list = channel->isMegagroup()
						? strong->groups
						: strong->channels;
					list.erase(
						ranges::remove(list, not_null(channel)),
						end(list));
				}
			}
			strong->holder = to;
		}
		if (to) {
			Activate(show, weak, to, username);
		} else {
			Release(weak);
		}
	}).fail([=](const MTP::Error &error) {
		Release(weak);
		MTP::ShowErrorFallback(show, error);
	}).handleAllErrors().send();
}

[[nodiscard]] rpl::producer<QString> TargetName(PeerData *peer) {
	if (peer) {
		return Info::Profile::NameValue(peer);
	}
	return tr::lng_wallet_collectible_assign_wallet();
}

[[nodiscard]] rpl::producer<TextWithEntities> ReassignText(
		const QString &username,
		PeerData *from,
		PeerData *to) {
	const auto name = tr::bold('@' + username);
	auto used = from
		? tr::lng_wallet_collectible_reassign_peer(
			lt_username,
			rpl::single(name),
			lt_name,
			rpl::single(tr::bold(from->name())),
			tr::marked)
		: tr::lng_wallet_collectible_reassign_wallet(
			lt_username,
			rpl::single(name),
			tr::marked);
	auto question = tr::lng_wallet_collectible_reassign_move(
		lt_name,
		TargetName(to) | rpl::map(tr::bold),
		tr::marked);
	return rpl::combine(
		std::move(used),
		std::move(question)
	) | rpl::map([](TextWithEntities first, const TextWithEntities &second) {
		return first.append(u"\n\n"_q).append(second);
	});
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

void ReassignBox(
		not_null<Ui::GenericBox*> box,
		std::shared_ptr<State> state,
		PeerData *from,
		PeerData *to) {
	box->addRow(
		CreateReassignPictures(box, state->backdrop, to),
		st::boxRowPadding + st::boostReplaceUserpicsPadding);
	box->addRow(object_ptr<Ui::FlatLabel>(
		box,
		tr::lng_wallet_collectible_reassign_title(),
		st::boxTitle));
	box->addSkip(st::defaultVerticalListSkip);
	const auto &padding = st::boxPadding;
	Ui::ConfirmBox(box, {
		.text = ReassignText(state->username, from, to),
		.confirmed = [=](Fn<void()> close) {
			Submit(state, from, to);
			close();
		},
		.confirmText = tr::lng_wallet_collectible_reassign_proceed(),
		.labelPadding = QMargins(
			padding.left(),
			0,
			padding.right(),
			padding.bottom()),
	});
}

void ChooseTarget(const std::shared_ptr<State> &state, PeerData *target) {
	const auto from = state->holder.current();
	if (!state->submitting && (target != from)) {
		state->show->showBox(Box(ReassignBox, state, from, target));
	}
}

void TargetsBox(
		not_null<Ui::GenericBox*> box,
		std::shared_ptr<State> state) {
	box->setStyle(st::giveawayGiftCodeBox);
	box->setWidth(st::boxWideWidth);
	box->setMaxHeight(st::boxMaxListHeight);
	box->setTitle(tr::lng_wallet_collectible_assign_title());

	auto &lifetime = box->lifetime();
	const auto delegate = lifetime.make_state<
		PeerListContentDelegateSimple
	>();
	const auto controller = lifetime.make_state<TargetsController>(
		state,
		[=](PeerData *target) { ChooseTarget(state, target); });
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

void ApplySelf(
		const std::shared_ptr<State> &state,
		const MTPVector<MTPUser> &result) {
	const auto session = &state->show->session();
	for (const auto &user : result.v) {
		if (user.type() == mtpc_user && user.c_user().is_self()) {
			const auto &data = user.c_user();
			const auto self = session->data().processUser(user);
			if (HoldsUsername(
					data.vusernames(),
					data.vusername(),
					state->username)) {
				state->found = self;
			}
			return;
		}
	}
	state->failed = true;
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
		if (HoldsUsername(
				data.vusernames(),
				data.vusername(),
				state->username)) {
			state->found = channel;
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
		const auto &data = user.c_user();
		const auto bot = session->data().processUser(user);
		const auto editable = bot->botInfo
			&& bot->botInfo->canEditInformation;
		if (editable) {
			state->bots.push_back(bot);
		}
		if (HoldsUsername(
				data.vusernames(),
				data.vusername(),
				state->username)) {
			if (editable) {
				state->found = bot;
			} else {
				state->failed = true;
			}
		}
	}
}

void FinishLoad(const std::shared_ptr<State> &state) {
	if (--state->loading > 0) {
		return;
	}
	const auto open = base::take(state->openPending);
	if (!state->failed) {
		state->holder = state->found;
		state->ready = true;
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
		not_null<Ui::GenericBox*> box,
		const std::shared_ptr<State> &state) {
	if (state->loading) {
		return;
	}
	state->loading = state->botAllowed ? 3 : 2;
	state->failed = false;
	state->error = std::nullopt;
	state->found = nullptr;
	state->channels.clear();
	state->groups.clear();
	state->located.clear();
	state->bots.clear();

	const auto fail = crl::guard(box, [=](const MTP::Error &error) {
		state->failed = true;
		if (!state->error) {
			state->error = error;
		}
		FinishLoad(state);
	});
	auto &api = state->show->session().api();
	api.request(MTPusers_GetUsers(
		MTP_vector<MTPInputUser>(1, MTP_inputUserSelf())
	)).done(crl::guard(box, [=](const MTPVector<MTPUser> &result) {
		ApplySelf(state, result);
		FinishLoad(state);
	})).fail(fail).send();
	api.request(MTPchannels_GetAdminedPublicChannels(
		MTP_flags(0)
	)).done(crl::guard(box, [=](const MTPmessages_Chats &result) {
		ApplyChannels(state, result);
		FinishLoad(state);
	})).fail(fail).send();
	if (state->botAllowed) {
		api.request(MTPbots_GetAdminedBots(
		)).done(crl::guard(box, [=](const MTPVector<MTPUser> &result) {
			ApplyBots(state, result);
			FinishLoad(state);
		})).fail(fail).send();
	}
}

} // namespace

Fn<void()> AddUsernameAssignedLine(
		not_null<Ui::GenericBox*> box,
		std::shared_ptr<Main::SessionShow> show,
		const QString &username,
		bool botAllowed,
		const Data::UniqueGiftBackdrop &backdrop) {
	const auto state = std::make_shared<State>(State{
		.show = std::move(show),
		.username = username,
		.backdrop = backdrop,
		.botAllowed = botAllowed,
	});
	Load(box, state);
	const auto open = [=] {
		if (state->ready.current()) {
			ShowTargetsBox(state);
		} else {
			state->openPending = true;
			Load(box, state);
		}
	};

	auto holder = state->holder.value(
	) | rpl::map([](PeerData *peer) {
		return TargetName(peer);
	}) | rpl::flatten_latest(
	) | rpl::map([](const QString &name) {
		return tr::link(tr::marked(name).append(' ').append(
			Ui::Text::IconEmoji(&st::textMoreIconEmoji)));
	});
	const auto line = box->addRow(
		object_ptr<Ui::SlideWrap<Ui::FlatLabel>>(
			box,
			object_ptr<Ui::FlatLabel>(
				box,
				tr::lng_wallet_collectible_assigned_to(
					lt_holder,
					std::move(holder),
					tr::marked),
				st::creditsBoxAboutDivider),
			QMargins(0, 0, 0, st::defaultVerticalListSkip)),
		style::al_top);
	line->entity()->setClickHandlerFilter([=](const auto &...) {
		open();
		return false;
	});
	line->toggleOn(state->ready.value());
	line->finishAnimating();
	return open;
}

} // namespace Wallet
