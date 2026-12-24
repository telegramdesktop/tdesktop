/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "settings/sections/settings_sticker_pack_selection.h"

#include "boxes/share_box.h"
#include "chat_helpers/sticker_pack_undo.h"
#include "data/stickers/data_stickers.h"
#include "data/data_session.h"
#include "info/info_wrap_widget.h"
#include "lang/lang_keys.h"
#include "lang/lang_numbers_animation.h"
#include "main/main_session.h"
#include "ui/boxes/confirm_box.h"
#include "window/window_session_controller.h"

#include "styles/style_layers.h"

namespace Settings {
namespace {

using Flag = Data::StickersSetFlag;

struct ChosenPacks {
	Data::StickersSetsOrder ids;
	QStringList links;
	bool removable = true;
};

bool CanSelect(const Data::StickersSet *set, Data::StickersType type) {
	return set
		&& (set->type() == type)
		&& (set->flags & Flag::Installed)
		&& !(set->flags & (Flag::Special | Flag::Archived));
}

ChosenPacks CollectPacks(
		not_null<Main::Session*> session,
		Data::StickersType type,
		const base::flat_set<uint64> &selected) {
	auto result = ChosenPacks();
	const auto emoji = (type == Data::StickersType::Emoji);
	const auto prefix = emoji ? u"addemoji/"_q : u"addstickers/"_q;
	const auto &stickers = session->data().stickers();
	const auto &order = emoji
		? stickers.emojiSetsOrder()
		: stickers.setsOrder();
	for (const auto id : order) {
		if (!selected.contains(id)) {
			continue;
		}
		const auto i = stickers.sets().find(id);
		if (i == stickers.sets().end() || !CanSelect(i->second.get(), type)) {
			continue;
		}
		const auto set = i->second.get();
		result.ids.push_back(id);
		if (!set->shortName.isEmpty()) {
			result.links.push_back(
				session->createInternalLinkFull(prefix + set->shortName));
		}
		result.removable &= emoji || !(set->flags & Flag::Official);
	}
	return result;
}

} // namespace

StickerPackSelection::StickerPackSelection(
	not_null<Ui::RpWidget*> owner,
	not_null<Window::SessionController*> controller,
	Data::StickersType type)
: _owner(owner)
, _controller(controller)
, _type(type) {
	const auto stickers = &controller->session().data().stickers();
	stickers->updated(type) | rpl::on_next([=] {
		auto selected = _selected.current();
		const auto &order = (_type == Data::StickersType::Emoji)
			? stickers->emojiSetsOrder()
			: stickers->setsOrder();
		for (const auto id : _selected.current()) {
			const auto i = stickers->sets().find(id);
			if (i == stickers->sets().end()
				|| !CanSelect(i->second.get(), _type)
				|| !order.contains(id)) {
				selected.remove(id);
			}
		}
		_selected = std::move(selected);
	}, owner->lifetime());
}

bool StickerPackSelection::active() const {
	return !_selected.current().empty();
}

rpl::producer<bool> StickerPackSelection::activeValue() const {
	return _selected.value() | rpl::map([](const auto &selected) {
		return !selected.empty();
	}) | rpl::distinct_until_changed();
}

auto StickerPackSelection::rowStateValue(uint64 id) const
-> rpl::producer<RowState> {
	return _selected.value() | rpl::map([=](const auto &selected) {
		return selected.empty()
			? RowState::Normal
			: selected.contains(id) ? RowState::Checked : RowState::Unchecked;
	}) | rpl::distinct_until_changed();
}

void StickerPackSelection::toggle(uint64 id) {
	auto selected = _selected.current();
	if (!selected.remove(id)) {
		selected.emplace(id);
	}
	_selected = std::move(selected);
}

void StickerPackSelection::clear() {
	_selected = base::flat_set<uint64>();
}

auto StickerPackSelection::selectedItemsValue() const
-> rpl::producer<Info::SelectedItems> {
	const auto session = &_controller->session();
	return _selected.value() | rpl::map([=](const auto &selected) {
		const auto packs = CollectPacks(session, _type, selected);
		auto result = Info::SelectedItems();
		result.title = [](int count) {
			return tr::lng_settings_packs_selected(
				tr::now,
				lt_count,
				count,
				Ui::StringWithNumbers::FromString);
		};
		result.stickerPacks = Info::SelectedStickerPacks{
			.count = int(packs.ids.size()),
			.canShare = (packs.links.size() == packs.ids.size()),
			.canRemove = packs.removable,
		};
		return result;
	});
}

void StickerPackSelection::selectionAction(Info::SelectionAction action) {
	using Action = Info::SelectionAction;
	switch (action) {
	case Action::Clear: clear(); break;
	case Action::Forward: share(); break;
	case Action::Archive: confirmChange(true); break;
	case Action::Delete: confirmChange(false); break;
	default: break;
	}
}

void StickerPackSelection::share() {
	const auto packs = CollectPacks(
		&_controller->session(),
		_type,
		_selected.current());
	if (!packs.ids.empty() && packs.links.size() == packs.ids.size()) {
		FastShareLink(_controller, packs.links.join(u'\n'));
	}
}

void StickerPackSelection::confirmChange(bool archive) {
	const auto session = &_controller->session();
	const auto type = _type;
	const auto selected = _selected.current();
	const auto packs = CollectPacks(session, type, selected);
	if (packs.ids.empty() || (!archive && !packs.removable)) {
		return;
	}
	auto box = Ui::MakeConfirmBox({
		.text = (archive
			? tr::lng_settings_archive_packs_sure
			: tr::lng_settings_remove_packs_sure)(
				lt_count,
				rpl::single(float64(packs.ids.size()))),
		.confirmed = crl::guard(_owner, [=] {
			const auto packs = CollectPacks(session, type, selected);
			if (packs.ids.empty() || (!archive && !packs.removable)) {
				return;
			}
			clear();
			ChatHelpers::RemoveStickerPacksWithUndo(
				session,
				packs.ids,
				archive);
		}),
		.confirmText = archive
			? tr::lng_archived_add()
			: tr::lng_box_remove(),
		.confirmStyle = archive ? nullptr : &st::attentionBoxButton,
	});
	_controller->show(std::move(box));
}

} // namespace Settings
