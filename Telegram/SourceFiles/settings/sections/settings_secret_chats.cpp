/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "settings/sections/settings_secret_chats.h"

#include "api/api_authorizations.h"
#include "apiwrap.h"
#include "core/application.h"
#include "core/core_settings.h"
#include "history/history_location_manager.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "settings/settings_builder.h"
#include "ui/widgets/buttons.h"
#include "window/window_session_controller.h"

#include "styles/style_settings.h"

namespace Settings {
namespace {

using namespace Builder;

void BuildSecretChatsOptions(SectionBuilder &builder) {
	const auto session = builder.session();
	const auto authorizations = &session->api().authorizations();
	const auto acceptSecretChats = builder.addButton({
		.id = u"secret_chats/accept"_q,
		.title = tr::lng_settings_accept_secret_chats(),
		.st = &st::settingsButtonNoIcon,
		.toggled = authorizations->secretChatsDisabledHereValue()
			| rpl::map(!rpl::mappers::_1),
		.keywords = { u"secret"_q, u"accept"_q, u"encrypted"_q },
		.highlight = { .rippleShape = true },
	});
	if (acceptSecretChats) {
		const auto show = builder.controller()->uiShow();
		authorizations->secretChatsSettingErrors(
		) | rpl::on_next([=] {
			show->showToast(
				tr::lng_settings_accept_secret_chats_failed(tr::now));
		}, acceptSecretChats->lifetime());
		acceptSecretChats->toggledChanges(
		) | rpl::filter(
			[=](bool value) {
			return (value
				== authorizations->secretChatsDisableRequestedHere());
		}) | rpl::on_next([=](bool value) {
			authorizations->toggleSecretChatsDisabledHere(!value);
		}, acceptSecretChats->lifetime());
	}
	builder.addButton({
		.id = u"secret_chats/map_previews"_q,
		.title = tr::lng_settings_secret_map_previews(),
		.st = &st::settingsButtonNoIcon,
		.label = Core::App().settings().secretMapPreviewsValue(
		) | rpl::map([](bool enabled) {
			return enabled
				? tr::lng_settings_cloud_password_on(tr::now)
				: tr::lng_settings_cloud_password_off(tr::now);
		}),
		.onClick = [controller = builder.controller()] {
			ChooseSecretMapPreviews(controller);
		},
		.keywords = { u"secret"_q, u"map"_q, u"location"_q },
	});
	const auto linkPreviews = builder.addButton(
		{
			.id = u"secret_chats/link_previews"_q,
			.title = tr::lng_settings_secret_link_previews(),
			.st = &st::settingsButtonNoIcon,
			.toggled = rpl::single(
			Core::App().settings().secretChatsLinkPreviews()),
			.keywords = {
				u"secret"_q,
				u"link"_q,
				u"preview"_q,
				u"webpage"_q
			},
			.highlight = { .rippleShape = true },
		});
	if (linkPreviews) {
		linkPreviews->toggledChanges(
		) | rpl::filter(
			[=](bool value) {
			const auto &settings = Core::App().settings();
			return value != settings.secretChatsLinkPreviews();
		}) | rpl::on_next([=](bool value) {
			Core::App().settings().setSecretChatsLinkPreviews(
				value);
			Core::App().saveSettingsDelayed();
		}, linkPreviews->lifetime());
	}
}

} // namespace

void BuildSecretChatsSection(Builder::SectionBuilder &builder) {
	builder.addSkip();
	builder.addSubsectionTitle({
		.id = u"secret_chats/section"_q,
		.title = tr::lng_settings_secret_chats(),
		.keywords = { u"secret"_q, u"chats"_q, u"encrypted"_q },
	});
	BuildSecretChatsOptions(builder);
	builder.addSkip();
	builder.addDivider();
}

} // namespace Settings
