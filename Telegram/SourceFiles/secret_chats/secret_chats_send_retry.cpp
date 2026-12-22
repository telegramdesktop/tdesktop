#include "secret_chats/secret_chats_send_retry.h"

#include "data/data_secret_chat.h"
#include "data/data_session.h"
#include "history/history.h"
#include "history/history_item.h"
#include "history/history_item_helpers.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "secret_chats/secret_chats_chat.h"
#include "secret_chats/secret_chats_instance.h"
#include "storage/localimageloader.h"
#include "ui/boxes/confirm_box.h"
#include "ui/text/text_utilities.h"
#include "window/window_session_controller.h"

namespace SecretChats {

void Instance::showFailedFile(
		not_null<Chat*> chat,
		std::shared_ptr<FilePrepareResult> file,
		Fn<void()> retry) {
	auto &data = _session->data();
	const auto history = data.history(chat->peer());
	auto fields = HistoryItemCommonFields{
		.id = data.nextLocalMessageId(),
		.flags = NewMessageFlags(chat->peer())
			| MessageFlag::HasFromId
			| (file->to.options.sendSilent()
				? MessageFlag::Silent
				: MessageFlag()),
		.from = _session->userPeerId(),
		.date = NewMessageDate(0),
		.mediaSpoiler = (file->to.options.ttlSeconds > 0),
	};
	const auto caption = TextWithEntities{
		file->caption.text,
		TextUtilities::ConvertTextTagsToEntities(file->caption.tags),
	};
	const auto item = (file->type == SendMediaType::Photo)
		? history->addNewLocalMessage(
			std::move(fields),
			data.processPhoto(file->photo, file->photoThumbs, chat->id()),
			caption)
		: history->addNewLocalMessage(
			std::move(fields),
			data.processDocument(file->document, nullptr, chat->id()),
			caption);
	_failedFiles.emplace(item->fullId(), std::move(retry));
	item->sendFailed();
	data.sendHistoryChangeNotifications();
}

Fn<void()> Instance::fileRetry(FullMsgId id) {
	if (!_failedFiles.contains(id)) {
		return nullptr;
	}
	return crl::guard(_session, [=] {
		const auto i = _failedFiles.find(id);
		const auto item = _session->data().message(id);
		if (i == end(_failedFiles) || !item || !item->hasFailed()) {
			return;
		}
		auto retry = std::move(i->second);
		_failedFiles.erase(i);
		_session->data().destroyMessageWithCacheCleanup(item);
		retry();
	});
}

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
			auto done = false;
			if (target->state().state == State::Ready) {
				done = co_await retry(target);
			}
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
