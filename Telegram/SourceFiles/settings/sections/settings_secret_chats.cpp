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

void BuildSecretChatsProtectionBanner(SectionBuilder &builder) {
	const auto session = builder.session();
	const auto local = &session->domain().local();
	auto protection = rpl::single(
		rpl::empty
	) | rpl::then(
		rpl::merge(
			local->localPasscodeChanged(),
			session->secretChats().lockStateChanges()
		)) | rpl::map([=] {
		return session->local().secretChatsProtection();
	}) | rpl::distinct_until_changed();
	auto text = std::move(protection) | rpl::map(
		[](Storage::Account::SecretChatsProtection protection) {
		auto status = QString();
		auto about = QString();
		switch (protection) {
		case Storage::Account::SecretChatsProtection::OsKeystore:
			status = tr::lng_secret_chats_protection_keystore(
				tr::now);
			about = tr::
				lng_secret_chats_protection_keystore_about(
				tr::now);
			break;
		case Storage::Account::SecretChatsProtection::Passcode:
			status = tr::lng_secret_chats_protection_passcode(
				tr::now);
			about = tr::
				lng_secret_chats_protection_passcode_about(
				tr::now);
			break;
		case Storage::Account::SecretChatsProtection::Locked:
		case Storage::Account::SecretChatsProtection::NotReady:
			status = tr::lng_secret_chats_protection_locked(
				tr::now);
			about = tr::lng_secret_chats_protection_locked_about(
				tr::now);
			break;
		}
		auto result = tr::marked();
		const auto title
			= tr::lng_secret_chats_protection_title(tr::now);
		result.append(Ui::Text::Bold(title));
		result.append(u"\n"_q);
		result.append(Ui::Text::Bold(std::move(status)));
		result.append(u"\n"_q);
		result.append(std::move(about));
		return result;
	});
	builder.add([=, text = std::move(text)](
			const WidgetContext &ctx) mutable {
		auto layout = object_ptr<Ui::VerticalLayout>(ctx.container);
		Ui::AddDividerText(layout.data(), std::move(text));
		return SectionBuilder::WidgetToAdd{
			.widget = std::move(layout)
		};
	});
}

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
	if (session->local().hasSecretChatDatabase()) {
		BuildSecretChatsProtectionBanner(builder);
	}
}

} // namespace Settings
