/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "settings/sections/settings_silent_send.h"

#include "lang/lang_keys.h"
#include "ui/controls/notify_toggle_button.h"
#include "ui/controls/warning_tooltip.h"
#include "ui/rect.h"
#include "ui/ui_utility.h"

#include "styles/style_chat_helpers.h"
#include "styles/style_settings.h"

namespace Settings {

void SetupSilentSendToggle(
		not_null<Ui::RpWidget*> section,
		not_null<Ui::RpWidget*> first,
		not_null<Ui::RpWidget*> second,
		bool silent,
		Fn<void(bool)> changed) {
	const auto bell = Ui::CreateChild<Ui::NotifyToggleButton>(
		section,
		st::stickersRemove,
		silent);
	rpl::combine(
		first->geometryValue(),
		second->geometryValue()
	) | rpl::on_next([=](QRect top, QRect bottom) {
		bell->moveToRight(
			st::settingsButtonRightSkip,
			rect::center(top.united(bottom)).y() - bell->height() / 2);
	}, bell->lifetime());
	const auto tooltip = bell->lifetime().make_state<Ui::WarningTooltip>();
	const auto showTooltip = [=] {
		const auto &tip = st::defaultImportantTooltip;
		const auto width = section->width()
			- tip.margin.left()
			- tip.margin.right()
			- tip.padding.left()
			- tip.padding.right();
		if (width <= st::defaultImportantTooltipLabel.minWidth) {
			return;
		}
		tooltip->show({
			.parent = section,
			.target = bell,
			.text = bell->silent()
				? tr::lng_settings_send_silent_on(tr::marked)
				: tr::lng_settings_send_silent_off(tr::marked),
			.side = RectPart::Top | RectPart::Left,
			.maxWidth = std::min(width, st::settingsSilentSendTooltipWidth),
			.duration = crl::time(5000),
		});
	};
	bell->events() | rpl::on_next([=](not_null<QEvent*> event) {
		if (event->type() == QEvent::Enter
			|| event->type() == QEvent::FocusIn) {
			showTooltip();
		} else if (event->type() == QEvent::Leave
			|| event->type() == QEvent::FocusOut) {
			tooltip->hide(anim::type::normal);
		}
	}, bell->lifetime());
	bell->addClickHandler([=] {
		changed(bell->silent());
		showTooltip();
	});
}

} // namespace Settings
