/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "boxes/sticker_destination_box.h"

#include "api/api_stickers_creator.h"
#include "chat_helpers/compose/compose_show.h"
#include "data/stickers/data_stickers_set.h"
#include "lang/lang_keys.h"
#include "settings/sections/settings_sticker_packs.h"
#include "settings/settings_common.h"
#include "ui/layers/generic_box.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/buttons.h"
#include "ui/wrap/vertical_layout.h"

#include "styles/style_chat_helpers.h"
#include "styles/style_menu_icons.h"
#include "styles/style_settings.h"

namespace Api {
namespace {

void StickerSetNameBox(
		not_null<Ui::GenericBox*> nameBox,
		Fn<void(StickerSetIdentifier, QString)> chosen) {
	nameBox->setTitle(tr::lng_sticker_pack_create());
	const auto field = nameBox->addRow(
		object_ptr<Ui::InputField>(
			nameBox,
			st::editStickerSetNameField,
			tr::lng_sticker_pack_name()));
	field->setMaxLength(50);
	nameBox->setFocusCallback([=] { field->setFocusFast(); });
	const auto submit = [=] {
		const auto title = field->getLastText().trimmed();
		if (title.isEmpty()) {
			field->showError();
		} else {
			nameBox->closeBox();
			chosen({}, title);
		}
	};
	nameBox->addButton(tr::lng_continue(), submit);
	field->submits() | rpl::on_next(submit, field->lifetime());
	nameBox->addButton(tr::lng_cancel(), [=] { nameBox->closeBox(); });
}

} // namespace

void ChooseStickerDestination(
		std::shared_ptr<ChatHelpers::Show> show,
		Fn<void(StickerSetIdentifier, QString)> chosen) {
	show->showBox(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(tr::lng_stickers_add_to_set());
		const auto layout = box->verticalLayout();
		const auto create = Settings::AddButtonWithIcon(
			layout,
			tr::lng_sticker_pack_create(),
			st::settingsStickerPackCreate,
			{ &st::menuIconStickerCreateActive });
		create->setClickedCallback([=] {
			show->showBox(
				Box(StickerSetNameBox, chosen),
				Ui::LayerOption::KeepOther);
		});
		if (const auto controller = show->resolveWindow()) {
			Settings::AddStickerPacks(
				layout,
				controller,
				Data::StickersType::Stickers,
				Settings::StickerPacksList::Created,
				nullptr,
				[=](not_null<Data::StickersSet*> set) {
					if (set->count >= kStickersInOwnedSetMax) {
						show->showToast(
							tr::lng_stickers_set_is_full(tr::now));
					} else {
						chosen(set->identifier(), {});
					}
				});
		}
		box->addButton(tr::lng_cancel(), [=] { box->closeBox(); });
	}));
}

} // namespace Api
