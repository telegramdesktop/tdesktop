/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "settings/sections/settings_sticker_pack_selection.h"

#include "apiwrap.h"
#include "boxes/share_box.h"
#include "data/stickers/data_stickers.h"
#include "data/data_session.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "ui/boxes/confirm_box.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/checkbox.h"
#include "ui/widgets/popup_menu.h"
#include "ui/wrap/vertical_layout.h"
#include "window/window_session_controller.h"

#include "styles/style_layers.h"
#include "styles/style_menu_icons.h"

namespace Settings {
namespace {

using Removal = Data::Stickers::Removal;
using Flag = Data::StickersSetFlag;

struct Selection {
	base::flat_set<uint64> checked;
	std::vector<std::pair<uint64, QString>> rows;
	Ui::RoundButton *actions = nullptr;
	bool sending = false;
};

struct ChosenPacks {
	Data::StickersSetsOrder ids;
	QVector<MTPInputStickerSet> inputs;
	QStringList links;
	bool removable = true;
};

ChosenPacks CollectPacks(
		not_null<Main::Session*> session,
		Data::StickersType type,
		const Selection &selection) {
	auto result = ChosenPacks();
	const auto emoji = (type == Data::StickersType::Emoji);
	const auto prefix = emoji ? u"addemoji/"_q : u"addstickers/"_q;
	const auto &stickers = session->data().stickers();
	for (const auto &[id, title] : selection.rows) {
		const auto i = stickers.sets().find(id);
		if (!selection.checked.contains(id) || i == stickers.sets().end()) {
			continue;
		}
		const auto set = i->second.get();
		if (!(set->flags & Flag::Installed)
			|| (set->flags & Flag::Archived)) {
			continue;
		}
		result.ids.push_back(id);
		result.inputs.push_back(set->mtpInput());
		if (!set->shortName.isEmpty()) {
			result.links.push_back(
				session->createInternalLinkFull(prefix + set->shortName));
		}
		if (!emoji && (set->flags & Flag::Official)) {
			result.removable = false;
		}
	}
	return result;
}

void UpdateActions(not_null<Selection*> state) {
	state->actions->setDisabled(state->sending || state->checked.empty());
}

void ConfirmChange(
		not_null<Ui::GenericBox*> box,
		not_null<Window::SessionController*> controller,
		not_null<Selection*> state,
		Data::StickersType type,
		ChosenPacks packs,
		Removal removal) {
	const auto archive = (removal == Removal::Archive);
	const auto session = &controller->session();
	const auto show = controller->uiShow();
	const auto weak = base::make_weak(box);
	controller->show(
		Ui::MakeConfirmBox({
			.text = (archive
				? tr::lng_settings_archive_packs_sure
				: tr::lng_settings_remove_packs_sure)(
					lt_count,
					rpl::single(float64(packs.ids.size()))),
			.confirmed = [=](Fn<void()> close) {
				close();
				if (!weak || state->sending) {
					return;
				}
				state->sending = true;
				weak->verticalLayout()->setEnabled(false);
				UpdateActions(state);
				const auto failed = [=] {
					if (weak) {
						state->sending = false;
						weak->verticalLayout()->setEnabled(true);
						UpdateActions(state);
					}
					show->showToast(Lang::Hard::ServerError());
				};
				using Flag = MTPmessages_ToggleStickerSets::Flag;
				const auto flags = archive
					? Flag::f_archive
					: Flag::f_uninstall;
				const auto inputs = MTP_vector(packs.inputs);
				auto call = session->api().request(
					MTPmessages_ToggleStickerSets(MTP_flags(flags), inputs));
				call.done([=](const MTPBool &result) {
					if (!mtpIsTrue(result)) {
						failed();
						return;
					}
					session->data().stickers().removeFromInstalled(
						type,
						packs.ids,
						removal);
					if (weak) {
						weak->closeBox();
					}
				}).fail(failed).send();
			},
			.confirmText = archive
				? tr::lng_archived_add()
				: tr::lng_box_remove(),
			.confirmStyle = archive ? nullptr : &st::attentionBoxButton,
		}),
		Ui::LayerOption::KeepOther);
}

void ShowActions(
		not_null<Ui::GenericBox*> box,
		not_null<Window::SessionController*> controller,
		not_null<Selection*> state,
		Data::StickersType type) {
	const auto packs = CollectPacks(&controller->session(), type, *state);
	if (state->sending || packs.ids.empty()) {
		return;
	}
	const auto button = state->actions;
	const auto menu = Ui::CreateChild<Ui::PopupMenu>(
		button,
		st::popupMenuWithIcons);
	if (packs.links.size() == packs.ids.size()) {
		menu->addAction(
			tr::lng_chat_link_share(tr::now),
			[=] { FastShareLink(controller, packs.links.join('\n')); },
			&st::menuIconShare);
	}
	const auto change = [=](Removal removal) {
		ConfirmChange(box, controller, state, type, packs, removal);
	};
	menu->addAction(
		tr::lng_archived_add(tr::now),
		[=] { change(Removal::Archive); },
		&st::menuIconArchive);
	if (packs.removable) {
		menu->addAction(
			tr::lng_box_remove(tr::now),
			[=] { change(Removal::Uninstall); },
			&st::menuIconRemove);
	}
	menu->popup(button->mapToGlobal(QPoint(button->width(), 0)));
}

void FillSelection(
		not_null<Ui::GenericBox*> box,
		not_null<Window::SessionController*> controller,
		Data::StickersType type,
		uint64 first) {
	box->setTitle(tr::lng_settings_select_packs());
	const auto state = box->lifetime().make_state<Selection>();
	state->checked.emplace(first);
	state->actions = box->addButton(tr::lng_settings_pack_actions(), [=] {
		ShowActions(box, controller, state, type);
	});
	box->addButton(tr::lng_cancel(), [=] { box->closeBox(); });

	const auto layout = box->verticalLayout();
	const auto stickers = &controller->session().data().stickers();
	rpl::single() | rpl::then(
		stickers->updated(type)
	) | rpl::on_next([=] {
		const auto &order = (type == Data::StickersType::Emoji)
			? stickers->emojiSetsOrder()
			: stickers->setsOrder();
		auto rows = std::vector<std::pair<uint64, QString>>();
		for (const auto id : order) {
			const auto i = stickers->sets().find(id);
			if (i == stickers->sets().end()) {
				continue;
			}
			const auto set = i->second.get();
			if (set->type() == type
				&& (set->flags & Flag::Installed)
				&& !(set->flags & (Flag::Special | Flag::Archived))) {
				rows.emplace_back(id, set->title);
			}
		}
		if (rows == state->rows && !rows.empty()) {
			return;
		}
		state->rows = std::move(rows);
		const auto previous = base::take(state->checked);
		const auto skip = st::boxLittleSkip;
		const auto padding = st::boxRowPadding + QMargins(0, skip, 0, skip);
		layout->clear();
		for (const auto &[id, title] : state->rows) {
			const auto checked = previous.contains(id);
			if (checked) {
				state->checked.emplace(id);
			}
			const auto row = layout->add(
				object_ptr<Ui::Checkbox>(
					layout,
					title,
					checked,
					st::defaultBoxCheckbox),
				padding);
			row->checkedChanges() | rpl::on_next([=, id = id](bool value) {
				if (value) {
					state->checked.emplace(id);
				} else {
					state->checked.remove(id);
				}
				UpdateActions(state);
			}, row->lifetime());
		}
		UpdateActions(state);
	}, box->lifetime());
}

} // namespace

void SelectStickerPacks(
		not_null<Window::SessionController*> controller,
		Data::StickersType type,
		uint64 first) {
	controller->show(Box(FillSelection, controller, type, first));
}

} // namespace Settings
