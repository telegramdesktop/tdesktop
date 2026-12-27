/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "settings/settings_zen_mode.h"

#include "core/application.h"
#include "core/core_settings.h"
#include "data/data_zen_mode.h"
#include "lang/lang_keys.h"
#include "settings/settings_common.h"
#include "ui/layers/generic_box.h"
#include "ui/widgets/buttons.h"
#include "ui/vertical_list.h"

#include "styles/style_layers.h"
#include "styles/style_menu_icons.h"
#include "styles/style_settings.h"

namespace Settings {

void ZenModeBox(not_null<Ui::GenericBox*> box) {
	using Flag = Data::ZenModeFlag;

	box->setStyle(st::layerBox);
	box->setTitle(tr::lng_zen_mode_title());
	box->setWidth(st::boxWideWidth);

	const auto container = box->verticalLayout();
	const auto settings = &Core::App().settings();

	container->add(object_ptr<Ui::SettingsButton>(
		container,
		tr::lng_zen_mode_enable(),
		st::powerSavingButtonNoIcon
	))->toggleOn(
		settings->zenModeValue()
	)->toggledChanges(
	) | rpl::filter([=](bool enabled) {
		return (enabled != settings->zenMode());
	}) | rpl::on_next([=](bool enabled) {
		settings->setZenMode(enabled);
	}, container->lifetime());

	Ui::AddSkip(container);
	Ui::AddDividerText(container, tr::lng_zen_mode_about());
	Ui::AddSkip(container);
	Ui::AddSubsectionTitle(
		container,
		tr::lng_zen_mode_hide(),
		st::powerSavingSubtitlePadding);

	const auto add = [&](
			Flag flag,
			rpl::producer<QString> text,
			const style::icon &icon) {
		AddButtonWithIcon(
			container,
			std::move(text),
			st::powerSavingButton,
			{ &icon }
		)->toggleOn(
			rpl::single(bool(settings->zenModeFlags() & flag))
		)->toggledChanges(
		) | rpl::on_next([=](bool hide) {
			const auto was = settings->zenModeFlags();
			settings->setZenModeFlags(hide ? (was | flag) : (was & ~flag));
		}, container->lifetime());
	};
	add(Flag::Stickers, tr::lng_zen_mode_stickers(), st::menuIconStickers);
	add(Flag::Emoji, tr::lng_zen_mode_emoji(), st::menuIconEmoji);
	add(Flag::Photos, tr::lng_zen_mode_photos(), st::menuIconPhoto);
	add(Flag::Videos, tr::lng_zen_mode_videos(), st::menuIconStartStream);
	add(Flag::Gifs, tr::lng_zen_mode_gifs(), st::menuIconGif);
	add(
		Flag::Stories,
		tr::lng_zen_mode_stories(),
		st::menuIconStoriesSavedSection);
	add(
		Flag::EmojiButton,
		tr::lng_zen_mode_emoji_button(),
		st::menuIconEmoji);

	box->addButton(tr::lng_box_done(), [=] { box->closeBox(); });
}

} // namespace Settings
