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

#if defined Q_OS_LINUX && defined QT_DBUS_LIB
#include "platform/linux/secret_chat_unlock_linux.h"
#endif

#include "styles/style_boxes.h"

namespace SecretChats {
namespace {

void ConfirmReset(not_null<Window::SessionController*> controller) {
	const auto weak = base::make_weak(controller);
	controller->show(
		Ui::MakeConfirmBox({
			.text = tr::lng_secret_chats_reset_about(),
			.confirmed = [weak](Fn<void()> close) {
				close();
				if (const auto strong = weak.get()) {
					auto &session = strong->session();
					if (session.local().resetIncompatibleSecretChats()
						&& session.secretChats().retryLocked()) {
						strong->showToast(
							tr::lng_secret_chats_reset_done(tr::now));
					} else {
						strong->show(
						Ui::MakeInformBox(
								tr::lng_secret_chats_reset_failed()));
					}
				}
			},
			.confirmText = tr::lng_secret_chats_reset(),
			.confirmStyle = &st::attentionBoxButton,
			.title = tr::lng_secret_chats_reset_title(),
		}));
}

void FinishRetry(
		not_null<Window::SessionController*> controller,
		bool retry) {
	auto &session = controller->session();
	auto &local = session.local();
	if (retry && !session.secretChats().updatesAllowed()) {
		local.retrySecretChatMaster();
	}
	const auto unlocked = retry && session.secretChats().retryLocked();
	if (unlocked) {
		controller->showToast(tr::lng_secret_chats_locked_unlocked(tr::now));
	} else if (local.secretChatDatabaseVersionUnsupported()) {
		ShowLockedBox(controller);
	} else {
		controller->show(
			Ui::MakeInformBox({
				.text = tr::lng_secret_chats_locked_still(),
				.confirmText = tr::lng_close(),
				.title = tr::lng_secret_chats_locked_title(),
			}));
	}
}

void Retry(not_null<Window::SessionController*> controller) {
#if defined Q_OS_LINUX && defined QT_DBUS_LIB
	auto &session = controller->session();
	auto &local = session.local();
	const auto weak = base::make_weak(controller);
	if (!session.secretChats().updatesAllowed()
		&& Storage::details::PromptSecretChatUnlock(
			local.basePath(),
			!local.hasSecretChatDatabase(),
			[=](bool unlocked) {
				if (const auto strong = weak.get()) {
					FinishRetry(strong, unlocked);
				}
			})) {
		return;
	}
#endif
	FinishRetry(controller, true);
}

} // namespace

void ShowLockedBox(not_null<Window::SessionController*> controller) {
	const auto &local = controller->session().local();
	if (local.secretChatDatabaseVersionUnsupported()) {
		const auto weak = base::make_weak(controller);
		controller->show(
			Ui::MakeConfirmBox({
				.text = tr::lng_secret_chats_locked_version(),
				.confirmed = [weak](Fn<void()> close) {
					close();
					if (const auto strong = weak.get()) {
						ConfirmReset(strong);
					}
				},
				.confirmText = tr::lng_secret_chats_reset(),
				.cancelText = tr::lng_close(),
				.title = tr::lng_secret_chats_locked_title(),
			}));
		return;
	}
	const auto weak = base::make_weak(controller);
	controller->show(
		Ui::MakeConfirmBox({
			.text = tr::lng_secret_chats_locked_about(),
			.confirmed = [weak](Fn<void()> close) {
				close();
				if (const auto strong = weak.get()) {
					Retry(strong);
				}
			},
			.confirmText = tr::lng_secret_chats_locked_retry(),
			.cancelText = tr::lng_close(),
			.title = tr::lng_secret_chats_locked_title(),
		}));
}

} // namespace SecretChats
