/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "settings/sections/settings_secret_chats.h"
#include "settings/sections/settings_secret_chat_protection.h"

#include "api/api_authorizations.h"
#include "apiwrap.h"
#include "core/application.h"
#include "core/core_settings.h"
#include "lang/lang_keys.h"
#include "main/main_domain.h"
#include "main/main_session.h"
#include "secret_chats/secret_chats_instance.h"
#include "settings/settings_builder.h"
#include "storage/storage_account.h"
#include "storage/storage_domain.h"
#include "ui/widgets/buttons.h"
#include "ui/wrap/vertical_layout.h"
#include "ui/vertical_list.h"

#include "styles/style_settings.h"

namespace Settings {
namespace {

using namespace Builder;

} // namespace

void BuildSecretChatsSection(Builder::SectionBuilder &builder) {
	const auto session = builder.session();
	builder.addDivider();

	builder.addSkip(st::settingsPrivacySkip);
	builder.addSubsectionTitle({
		.id = u"secret_chats/section"_q,
		.title = tr::lng_settings_secret_chats(),
		.keywords = { u"secret"_q, u"chats"_q, u"encrypted"_q },
	});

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
		acceptSecretChats->toggledChanges(
		) | rpl::filter(
			[=](bool value) {
			return (value
				== authorizations->secretChatsDisabledHere());
		}) | rpl::on_next([=](bool value) {
			authorizations->toggleSecretChatsDisabledHere(!value);
		}, acceptSecretChats->lifetime());
	}
	builder.addSkip();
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
	builder.addSkip();
	BuildSecretChatsProtection(builder);
}

} // namespace Settings
