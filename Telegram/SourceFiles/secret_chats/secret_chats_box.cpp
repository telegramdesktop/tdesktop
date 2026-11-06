/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "secret_chats/secret_chats_box.h"

#include "base/weak_ptr.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "secret_chats/secret_chats_instance.h"
#include "storage/storage_account.h"
#include "ui/boxes/confirm_box.h"
#include "ui/layers/generic_box.h"
#include "window/window_session_controller.h"

namespace SecretChats {
namespace {

void Retry(not_null<Window::SessionController*> controller) {
	auto &session = controller->session();
	auto &local = session.local();
	local.retrySecretChatMaster();
	const auto unlocked = session.secretChats().retryLocked();
	controller->showToast(unlocked
		? tr::lng_secret_chats_locked_unlocked(tr::now)
		: tr::lng_secret_chats_locked_still(tr::now));
}

} // namespace

void ShowLockedBox(not_null<Window::SessionController*> controller) {
	const auto weak = base::make_weak(controller);
	controller->show(
		Ui::MakeInformBox({
			.text = tr::lng_secret_chats_locked_about(),
			.confirmed = [weak](Fn<void()> close) {
				close();
				if (const auto strong = weak.get()) {
					Retry(strong);
				}
			},
			.confirmText = tr::lng_secret_chats_locked_retry(),
			.title = tr::lng_secret_chats_locked_title(),
		}));
}

} // namespace SecretChats
