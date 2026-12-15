/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "settings/sections/settings_secret_chat_protection.h"

#include "boxes/stacked_box_actions.h"
#include "core/application.h"
#include "lang/lang_keys.h"
#include "main/session/session_show.h"
#include "main/main_domain.h"
#include "main/main_session.h"
#include "secret_chats/secret_chats_instance.h"
#include "settings/settings_builder.h"
#include "storage/storage_account.h"
#include "storage/storage_domain.h"
#include "ui/layers/generic_box.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/checkbox.h"
#include "ui/widgets/labels.h"
#include "ui/vertical_list.h"
#include "wallet/wallet_key_protection.h"
#include "window/window_session_controller.h"

#include "styles/style_boxes.h"
#include "styles/style_settings.h"

namespace Settings {
namespace {

using namespace Builder;

using Protection = Storage::Account::SecretChatsProtection;
using Mode = Storage::details::SecretChatMasterMode;

QString ProtectionLabel(Protection protection) {
	switch (protection) {
	case Protection::OsKeystore: return tr::lng_secret_protection_system(
		tr::now);
	case Protection::LocalKey:
		return tr::lng_secret_protection_auto(tr::now);
	case Protection::Passcode: return tr::lng_secret_protection_code(tr::now);
	case Protection::Locked: return tr::lng_secret_protection_locked(tr::now);
	case Protection::NotReady: return tr::lng_secret_protection_auto(tr::now);
	}
	Unexpected("Unknown secret chat protection.");
}

void ProtectionBox(
		not_null<Ui::GenericBox*> box,
		std::shared_ptr<Main::SessionShow> show,
		Fn<void()> enabled) {
	const auto session = &show->session();
	const auto selected = session->local().selectedSecretChatsProtection();
	const auto status = session->local().hasSecretChatDatabase()
		? session->local().secretChatsProtection()
		: Protection::NotReady;
	const auto supportsSystem = session->local(
		).supportsSecretChatSystemProtection();
	const auto profile = !supportsSystem
		&& (selected == Mode::LocalKey
			|| (!selected && status == Protection::NotReady));
	const auto passcode = selected
		? (*selected == Mode::Passcode)
		: (status == Protection::Passcode);
	const auto group = std::make_shared<Ui::RadioenumGroup<bool>>(passcode);
	box->setTitle(tr::lng_secret_chats_protection_title());
	const auto add = [&](bool code, const QString &label,
		rpl::producer<QString> about) {
		const auto radio = box->addRow(object_ptr<Ui::Radioenum<bool>>(
			box, group, code, label, st::settingsSendType));
		radio->setDisabled(!code && !supportsSystem && !profile);
		const auto indent = st::defaultRadio.diameter +
			st::settingsSendType.textPosition.x();
		box->addRow(object_ptr<Ui::FlatLabel>(
			box, std::move(about), st::settingsExperimentalAbout),
			style::margins(st::boxRowPadding.left() + indent, 0,
				st::boxRowPadding.right(), 0));
	};
	const auto addPasscode = [&] {
		add(true, ProtectionLabel(Protection::Passcode),
			tr::lng_secret_protection_code_about());
	};
	const auto addSystem = [&] {
		add(
			false,
			ProtectionLabel(profile
				? Protection::LocalKey
				: Protection::OsKeystore),
			tr::lng_secret_protection_system_about());
	};
	if (enabled) {
		addPasscode();
		box->addSkip(st::boxOptionListSkip);
		addSystem();
	} else {
		addSystem();
		box->addSkip(st::boxOptionListSkip);
		addPasscode();
	}
	const auto busy = box->lifetime().make_state<bool>(false);
	const auto apply = [=](bool code, Storage::PasscodeVerification proof) {
		if (!show->valid() || selected != session->local(
			).selectedSecretChatsProtection()) {
			box->closeBox();
			return;
		}
		auto &domain = session->domain().local();
		const auto locked = domain.appLockEnabled();
		const auto saved = domain.chooseSecretChatProtection(
			&session->local(),
			code,
			proof);
		if (!locked && domain.appLockEnabled()) {
			Core::App().localPasscodeChanged();
		}
		if (!saved) {
			*busy = false;
			show->showToast(tr::lng_secret_protection_failed(tr::now));
			return;
		}
		if (enabled) {
			enabled();
		}
		box->closeBox();
	};
	auto action = group->value() | rpl::map([=](bool code) {
		if (enabled) {
			if (!code) {
				return profile
					? tr::lng_continue(tr::now)
					: tr::lng_secret_protection_use_system(tr::now);
			}
			return session->domain().local().hasPasscode()
				? tr::lng_secret_protection_use_code(tr::now)
				: tr::lng_passcode_create_title(tr::now);
		}
		return tr::lng_settings_save(tr::now);
	});
	Ui::StackedBoxActions actions(box);
	box->addSkip(st::boxOptionListSkip);
	actions.add(std::move(action))->setClickedCallback([=] {
		if (*busy || !show->valid()) {
			return;
		}
		*busy = true;
		const auto code = group->current();
		if (!code && !session->domain().local().hasPasscode()) {
			apply(false, {});
			return;
		}
		Wallet::RequestProfilePasscode(show, tr::lng_secret_protection_create(
			),
			crl::guard(box, [=](Wallet::SecureBytes bytes) {
				if (bytes.empty() || !show->valid()) {
					*busy = false;
					return;
				}
				Wallet::MintVerificationOnWorker(box, bytes, crl::guard(box,
					[=](std::optional<Storage::PasscodeVerification> proof) {
						if (proof) {
							apply(code, *proof);
						} else {
							*busy = false;
						}
					}));
			}));
	});
	actions.add(tr::lng_cancel())->setClickedCallback([=] {
		box->closeBox();
	});
}

} // namespace

void ChooseInitialSecretChatProtection(
		not_null<Window::SessionController*> controller,
		Fn<void()> enabled) {
	const auto session = &controller->session();
	if (session->local().selectedSecretChatsProtection()) {
		enabled();
		return;
	}
	auto &domain = session->domain().local();
	if (!domain.hasPasscode()
		&& domain.chooseSecretChatProtection(&session->local(), false, {})) {
		enabled();
		return;
	}
	const auto show = Main::MakeSessionShow(controller->uiShow(), session);
	show->showBox(Box(ProtectionBox, show, std::move(enabled)));
}

void BuildSecretChatsProtection(Builder::SectionBuilder &builder) {
	const auto session = builder.session();
	const auto controller = builder.controller();
	auto label = rpl::single(rpl::empty) | rpl::then(rpl::merge(
		session->domain().local().secretChatProtectionChanges(),
		session->domain().local().localPasscodeChanged(),
		session->secretChats().lockStateChanges()
	)) | rpl::map([=] {
		if (session->local().hasSecretChatDatabase()) {
			return ProtectionLabel(session->local().secretChatsProtection());
		}
		const auto policy = session->local().selectedSecretChatsProtection();
		return (!policy || policy == Mode::LocalKey)
			? ProtectionLabel(Protection::NotReady)
			: ProtectionLabel((*policy == Mode::Passcode) ?
				Protection::Passcode : Protection::OsKeystore);
	});
	builder.addButton({
		.id = u"secret_chats/protection"_q,
		.title = tr::lng_secret_chats_protection_title(),
		.st = &st::settingsButtonNoIcon,
		.label = std::move(label),
		.onClick = [=] {
			const auto show = Main::MakeSessionShow(controller->uiShow(),
				session);
			show->showBox(Box(ProtectionBox, show, Fn<void()>()));
		},
	});
}

} // namespace Settings
