/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "boxes/pin_messages_box.h"

#include "apiwrap.h"
#include "data/data_chat.h"
#include "data/data_messages.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "history/history.h"
#include "history/history_item.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "ui/boxes/confirm_box.h"
#include "ui/widgets/checkbox.h"
#include "ui/widgets/popup_menu.h"
#include "window/window_session_controller.h"

#include "styles/style_boxes.h"
#include "styles/style_layers.h"
#include "styles/style_menu_icons.h"

namespace {

constexpr auto kMaxPinSelection = 20;

[[nodiscard]] bool IsOldForPin(
		MsgId id,
		not_null<PeerData*> peer,
		MsgId topicRootId,
		PeerId monoforumPeerId) {
	const auto normal = peer->migrateToOrMe();
	const auto migrated = normal->migrateFrom();
	const auto top = Data::ResolveTopPinnedId(
		normal,
		topicRootId,
		monoforumPeerId,
		migrated);
	if (!top) {
		return false;
	} else if (peer == migrated) {
		return peerIsChannel(top.peer) || (id < top.msg);
	} else if (migrated) {
		return peerIsChannel(top.peer) && (id < top.msg);
	} else {
		return (id < top.msg);
	}
}

void PinBox(
		not_null<Ui::GenericBox*> box,
		not_null<HistoryItem*> item,
		MessageIdsList selected,
		Fn<void()> onConfirmed) {
	struct State {
		base::weak_qptr<Ui::Checkbox> pinForPeer;
		base::weak_qptr<Ui::Checkbox> notify;
		bool confirmed = false;
	};

	const auto peer = item->history()->peer;
	const auto session = &peer->session();
	const auto batch = !selected.empty();
	const auto msgId = item->id;
	const auto topicRootId = item->topic() ? item->topicRootId() : MsgId();
	const auto monoforumPeerId = item->history()->peer->amMonoforumAdmin()
		? item->sublistPeerId()
		: PeerId();
	const auto pinningOld = IsOldForPin(
		msgId,
		peer,
		topicRootId,
		monoforumPeerId);
	const auto state = box->lifetime().make_state<State>();
	const auto api = box->lifetime().make_state<MTP::Sender>(
		&peer->session().mtp());

	auto checkbox = [&]() -> object_ptr<Ui::Checkbox> {
		if (peer->isUser() && !peer->isSelf()) {
			auto object = object_ptr<Ui::Checkbox>(
				box,
				tr::lng_pinned_also_for_other(
					tr::now,
					lt_user,
					peer->shortName()),
				false,
				st::urlAuthCheckbox);
			object->setAllowTextLines();
			state->pinForPeer = base::make_weak(object.data());
			return object;
		} else if (!pinningOld
			&& (peer->isChat() || peer->isMegagroup())
			&& !peer->isMonoforum()) {
			auto object = object_ptr<Ui::Checkbox>(
				box,
				tr::lng_pinned_notify(tr::now),
				true,
				st::urlAuthCheckbox);
			object->setAllowTextLines();
			state->notify = base::make_weak(object.data());
			return object;
		}
		return { nullptr };
	}();

	auto pinMessage = [=] {
		if (state->confirmed) {
			return;
		}

		state->confirmed = true;
		auto flags = MTPmessages_UpdatePinnedMessage::Flags(0);
		if (state->notify && !state->notify->checked()) {
			flags |= MTPmessages_UpdatePinnedMessage::Flag::f_silent;
		}
		if (state->pinForPeer && !state->pinForPeer->checked()) {
			flags |= MTPmessages_UpdatePinnedMessage::Flag::f_pm_oneside;
		}
		if (batch) {
			const auto finish = crl::guard(box, [=] { box->closeBox(); });
			const auto fail = crl::guard(box, [=](const MTP::Error &error) {
				MTP::ShowErrorFallback(box->uiShow(), error);
				box->closeBox();
			});
			const auto send = [=](auto self, size_t index) -> void {
				auto &api = session->api();
				while (index < selected.size()) {
					const auto id = selected[index];
					const auto item = session->data().message(id);
					++index;
					if (!item || !item->canPin() || item->isPinned()) {
						continue;
					}
					auto requestFlags = flags;
					if (index != selected.size()) {
						using Flag = MTPmessages_UpdatePinnedMessage::Flag;
						requestFlags |= Flag::f_silent;
					}
					auto request = MTPmessages_UpdatePinnedMessage(
						MTP_flags(requestFlags),
						item->history()->peer->input(),
						MTP_int(item->id));
					const auto done = [=](const MTPUpdates &result) {
						session->api().applyUpdates(result);
						self(self, index);
					};
					auto pending = api.request(std::move(request));
					pending.done(done).fail(fail).send();
					return;
				}
				finish();
			};
			onConfirmed();
			send(send, 0);
			return;
		}
		auto request = MTPmessages_UpdatePinnedMessage(
			MTP_flags(flags),
			peer->input(),
			MTP_int(msgId));
		api->request(std::move(request)).done([=](const MTPUpdates &result) {
			peer->session().api().applyUpdates(result);
			box->closeBox();
		}).fail([=] {
			box->closeBox();
		}).send();
	};

	Ui::ConfirmBox(
		box,
		{
			.text = (batch
				? tr::lng_pinned_pin_many_sure(
					lt_count,
					rpl::single(int(selected.size())) | tr::to_count())
				: pinningOld
				? tr::lng_pinned_pin_old_sure()
				: (peer->isChat() || peer->isMegagroup())
				? tr::lng_pinned_pin_sure_group()
				: tr::lng_pinned_pin_sure()),
			.confirmed = std::move(pinMessage),
			.confirmText = tr::lng_pinned_pin(),
		});

	if (checkbox) {
		auto padding = st::boxPadding;
		padding.setTop(padding.bottom());
		box->addRow(std::move(checkbox), std::move(padding));
	}
}

} // namespace

void PinMessageBox(
		not_null<Ui::GenericBox*> box,
		not_null<HistoryItem*> item) {
	PinBox(box, item, {}, nullptr);
}

bool AddPinSelectedMessagesAction(
		not_null<Ui::PopupMenu*> menu,
		not_null<Window::SessionController*> controller,
		const MessageIdsList &selected,
		Fn<void()> onConfirmed) {
	if (selected.size() < 2 || selected.size() > kMaxPinSelection) {
		return false;
	}
	const auto session = &controller->session();
	auto ids = MessageIdsList();
	for (const auto &id : selected) {
		const auto item = session->data().message(id);
		if (!item || !item->canPin()) {
			return false;
		} else if (!item->isPinned()) {
			ids.push_back(id);
		}
	}
	if (ids.empty()) {
		return false;
	}
	const auto position = [&](const FullMsgId &id) {
		return session->data().message(id)->position();
	};
	ranges::sort(ids, ranges::less(), position);
	const auto pin = crl::guard(controller, [=] {
		if (const auto item = session->data().message(ids.back())) {
			controller->show(
				Box(PinBox, item, ids, onConfirmed),
				Ui::LayerOption::CloseOther);
		}
	});
	menu->addAction(
		tr::lng_context_pin_selected(tr::now),
		pin,
		&st::menuIconPin);
	return true;
}
