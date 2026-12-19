/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/history_location_manager.h"

#include "core/application.h"
#include "core/core_settings.h"
#include "core/file_utilities.h"
#include "lang/lang_keys.h"
#include "platform/platform_specific.h"
#include "ui/boxes/confirm_box.h"
#include "window/window_session_controller.h"

void ChooseSecretMapPreviews(
		not_null<Window::SessionController*> controller) {
	const auto save = [](bool value, Fn<void()> close) {
		Core::App().settings().setSecretMapPreviews(value);
		close();
	};
	controller->show(
		Ui::MakeConfirmBox({
			.text = tr::lng_secret_map_ask(tr::now),
			.confirmed = [=](Fn<void()> close) {
				save(true, std::move(close));
			},
			.cancelled = [=](Fn<void()> close) {
				save(false, std::move(close));
			},
			.confirmText = tr::lng_sure_enable(tr::now),
			.cancelText = tr::lng_settings_auto_night_disable(tr::now),
			.strictCancel = true,
			.verticalButtons = true,
		}));
}

QString LocationClickHandler::copyToClipboardText() const {
	return _text;
}

QString LocationClickHandler::copyToClipboardContextItemText() const {
	return tr::lng_context_copy_link(tr::now);
}

void LocationClickHandler::onClick(ClickContext context) const {
	Platform::LaunchMaps(_point, [text = _text] {
		File::OpenUrl(text);
	});
}

void LocationClickHandler::setup() {
	_text = Url(_point);
}

QString LocationClickHandler::Url(const Data::LocationPoint &point) {
	const auto latlon = point.latAsString() + ',' + point.lonAsString();
	return u"https://maps.google.com/maps?q="_q
		+ latlon
		+ u"&ll="_q
		+ latlon
		+ u"&z=16"_q;
}
