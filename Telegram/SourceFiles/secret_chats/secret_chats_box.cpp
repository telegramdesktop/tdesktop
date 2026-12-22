/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "secret_chats/secret_chats_box.h"

#include "base/weak_ptr.h"
#include "boxes/stacked_box_actions.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "secret_chats/secret_chats_instance.h"
#include "storage/storage_account.h"
#include "ui/boxes/confirm_box.h"
#include "ui/layers/generic_box.h"
#include "ui/widgets/buttons.h"
#include "ui/vertical_list.h"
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
					session.secretChats().postUserAction([
						weak,
						&session
					]() -> Task<> {
						auto ok = co_await session.local()
							.resetIncompatibleSecretChats();
						if (ok) {
							ok = co_await session.secretChats().retryLocked();
						}
						if (!weak) {
							co_return;
						} else if (ok) {
							weak->showToast(
								tr::lng_secret_chats_reset_done(tr::now));
						} else {
							weak->show(
								Ui::MakeInformBox(
									tr::lng_secret_chats_reset_failed()));
						}
					});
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
	const auto weak = base::make_weak(controller);
	session.secretChats().postUserAction([weak, retry, &session]() -> Task<> {
		auto &local = session.local();
		if (!retry) {
			local.cancelSecretChatRetry();
		} else if (!session.secretChats().updatesAllowed()) {
			co_await local.retrySecretChatMaster();
		}
		auto unlocked = false;
		if (retry) {
			unlocked = co_await session.secretChats().retryLocked();
		}
		if (!weak) {
			co_return;
		} else if (unlocked) {
			weak->showToast(tr::lng_secret_chats_locked_unlocked(tr::now));
		} else if (local.canResetSecretChats()) {
			ShowLockedBox(weak.get());
		} else {
			weak->show(
				Ui::MakeInformBox({
					.text = tr::lng_secret_chats_locked_still(),
					.confirmText = tr::lng_close(),
					.title = tr::lng_secret_chats_locked_title(),
				}));
		}
	});
}

void Retry(not_null<Window::SessionController*> controller) {
#if defined Q_OS_LINUX && defined QT_DBUS_LIB
	auto &session = controller->session();
	auto &local = session.local();
	if (!session.secretChats().updatesAllowed()) {
		const auto weak = base::make_weak(controller);
		const auto path = local.basePath();
		const auto creating = !local.hasSecretChatDatabase();
		crl::async([=] {
			const auto prompt = Storage::details::SecretChatUnlockPrompt(
				path,
				creating);
			crl::on_main([=] {
				if (!weak) {
					return;
				}
				const auto done = [=](bool unlocked) {
					if (const auto strong = weak.get()) {
						FinishRetry(strong, unlocked);
					}
				};
				if (prompt.isEmpty()) {
					done(true);
				} else {
					Storage::details::ShowSecretChatPrompt(prompt, done);
				}
			});
		});
		return;
	}
#endif
	FinishRetry(controller, true);
}

} // namespace

void ShowLockedBox(not_null<Window::SessionController*> controller) {
	const auto &local = controller->session().local();
	const auto incompatible = local.secretChatDatabaseVersionUnsupported();
	const auto canReset = local.canResetSecretChats();
	const auto weak = base::make_weak(controller);
	const auto box = controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		Ui::ConfirmBox(
			box,
			{
				.text = incompatible
					? tr::lng_secret_chats_locked_version()
					: tr::lng_secret_chats_locked_about(),
				.confirmed = [weak](Fn<void()> close) {
					close();
					if (const auto strong = weak.get()) {
						Retry(strong);
					}
				},
				.confirmText = tr::lng_secret_chats_locked_retry(),
				.cancelText = tr::lng_close(),
				.title = tr::lng_secret_chats_locked_title(),
				.verticalButtons = true,
			});
		if (canReset) {
			Ui::AddSkip(box->verticalLayout());
			auto actions = Ui::StackedBoxActions(box->verticalLayout());
			actions.add(
				tr::lng_secret_chats_reset(),
				st::attentionBoxButton
			)->setClickedCallback([=] {
				box->closeBox();
				if (const auto strong = weak.get()) {
					ConfirmReset(strong);
				}
			});
		}
	}));
	if (box) {
		controller->session().secretChats().unlocked(
		) | rpl::on_next([=] {
			if (box) {
				box->closeBox();
			}
		}, box->lifetime());
	}
}

} // namespace SecretChats
