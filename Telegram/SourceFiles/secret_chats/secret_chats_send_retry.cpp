#include "secret_chats/secret_chats_send_retry.h"

#include "data/data_secret_chat.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "secret_chats/secret_chats_chat.h"
#include "ui/boxes/confirm_box.h"
#include "window/window_session_controller.h"

namespace SecretChats {

void OfferFileSendRetry(
		not_null<Chat*> chat,
		Fn<Task<bool>(not_null<Chat*>)> retry) {
	const auto peer = chat->peer();
	const auto controller = peer->session().tryResolveWindow(peer);
	if (!controller) {
		LOG(("SecretChats Error: no window for failed upload."));
		return;
	}
	const auto weak = base::make_weak(chat);
	const auto window = base::make_weak(controller);
	const auto pending = std::make_shared<bool>(false);
	const auto confirm = [=](Fn<void()> close) {
		const auto target = weak.get();
		if (!target || target->state().state != State::Ready) {
			close();
			return;
		} else if (std::exchange(*pending, true)) {
			return;
		}
		const auto queued = target->post([=]() -> Task<> {
			const auto done = target->state().state == State::Ready
				&& co_await retry(target);
			*pending = false;
			if (window) {
				if (done) {
					close();
				} else {
					window->showToast(
						tr::lng_secret_message_not_saved(tr::now));
				}
			}
		});
		if (!queued) {
			*pending = false;
			if (window) {
				window->showToast(tr::lng_secret_message_not_saved(tr::now));
			}
		}
	};
	controller->show(
		Ui::MakeConfirmBox({
			.text = tr::lng_secret_message_not_saved(),
			.confirmed = crl::guard(controller, confirm),
			.confirmText = tr::lng_secret_send_retry(),
			.title = peer->name(),
		}));
}

} // namespace SecretChats
