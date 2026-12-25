/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/controls/history_view_compose_stash.h"

#include "api/api_common.h"
#include "apiwrap.h"
#include "boxes/send_files_box.h"
#include "chat_helpers/compose/compose_show.h"
#include "core/application.h"
#include "data/components/ephemeral_messages.h"
#include "data/data_changes.h"
#include "data/data_chat_participant_status.h"
#include "data/data_peer.h"
#include "history/view/history_view_corner_buttons.h"
#include "history/history.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "menu/menu_send.h"
#include "ui/widgets/popup_menu.h"

#include "styles/style_chat_helpers.h"
#include "styles/style_menu_icons.h"

namespace HistoryView::Controls {
namespace {

void FillStashMenu(
		not_null<Ui::PopupMenu*> menu,
		std::shared_ptr<ChatHelpers::Show> show,
		const SendMenu::Details &details,
		Fn<void()> remove,
		Fn<void(Api::SendOptions)> send) {
	using Type = SendMenu::Type;
	const auto type = details.type;
	menu->addAction(
		tr::lng_context_delete_msg(tr::now),
		std::move(remove),
		&st::menuIconDelete);
	if (type != Type::Disabled && type != Type::Reminder) {
		SendMenu::AddAlternateSendAction(
			menu,
			st::defaultComposeIcons,
			details.silentByDefault,
			send);
	}
	if (type == Type::Scheduled
		|| type == Type::ScheduledToUser
		|| type == Type::Reminder) {
		const auto schedule = SendMenu::DefaultCallback(show, send);
		menu->addAction(
			((type == Type::Reminder)
				? tr::lng_reminder_message(tr::now)
				: tr::lng_schedule_message(tr::now)),
			[=] {
				schedule({ .type = SendMenu::ActionType::Schedule }, details);
			},
			&st::defaultComposeIcons.menuSchedule);
	}
	menu->addAction(
		tr::lng_context_send_message(tr::now),
		[=] { send({}); },
		&st::menuIconSend);
}

void KeepOlder(
		not_null<History*> history,
		Data::DraftKey key,
		std::unique_ptr<Data::ComposeStash> older) {
	if (!older) {
		return;
	} else if (const auto stash = history->composeStash(key)) {
		stash->older = std::move(older);
	} else {
		history->setComposeStash(key, std::move(older));
	}
}

} // namespace

StashManager::StashManager(StashManagerDescriptor &&descriptor)
: _data(std::move(descriptor)) {
	_data.buttons->stashClicks(
	) | rpl::on_next([=] {
		exchange();
	}, _lifetime);

	_data.buttons->setStashMenuFiller(
		crl::guard(this, [=](not_null<Ui::PopupMenu*> menu) {
			if (!current()) {
				return;
			}
			FillStashMenu(
				menu,
				_data.show,
				_data.menuDetails(),
				crl::guard(this, [=] { remove(); }),
				crl::guard(this, [=](Api::SendOptions options) {
					sendStashed(options);
				}));
		}));

	_data.session->changes().historyUpdates(
		Data::HistoryUpdate::Flag::ComposeStash
	) | rpl::filter([=](const Data::HistoryUpdate &update) {
		return (update.history.get() == _data.history());
	}) | rpl::on_next([=] {
		updateButton();
	}, _lifetime);
}

StashManager::~StashManager() = default;

Data::ComposeStash *StashManager::current() const {
	const auto history = _data.history();
	return history ? history->composeStash(_data.key()) : nullptr;
}

bool StashManager::applicable(const Data::ComposeStash &stash) const {
	const auto history = _data.history();
	return history
		&& _data.allowed()
		&& (stash.hasFiles()
			? !Data::FileRestrictionError(
				history->peer,
				stash.files,
				std::nullopt)
			: (_data.canSendTexts() || !stash.hasText()));
}

bool StashManager::checkApplicable(const Data::ComposeStash &stash) const {
	if (applicable(stash)) {
		return true;
	} else if (stash.hasFiles()) {
		_data.filesError(stash.files);
	}
	return false;
}

FullMsgId StashManager::composerPrivateReplyId() const {
	const auto peer = _data.history()->peer;
	const auto id = _data.sendReply();
	return ((peer->isChat() || peer->isMegagroup())
		&& _data.session->ephemeralMessages().isEphemeralBotReply(id))
		? id
		: FullMsgId();
}

std::unique_ptr<Data::ComposeStash> StashManager::takeComposer() {
	const auto privateReplyId = composerPrivateReplyId();
	auto result = _data.take();
	if (result && result->hasText()) {
		result->privateReplyId = privateReplyId;
	}
	return result;
}

bool StashManager::canExchange() const {
	return _data.allowed() && (_data.hasContent() || current());
}

bool StashManager::exchange() {
	const auto history = _data.history();
	const auto key = history ? _data.key() : Data::DraftKey::None();
	if (!key || !_data.allowed()) {
		return false;
	} else if (const auto stashed = history->composeStash(key)) {
		if (!checkApplicable(*stashed)) {
			return false;
		}
	} else if (!_data.hasContent()) {
		return false;
	}
	auto taken = history->takeComposeStash(key);
	auto now = takeComposer();
	if (taken && !applyStash(*taken)) {
		restore(history, key, std::move(taken), std::move(now));
		return true;
	}
	if (now) {
		history->setComposeStash(key, std::move(now));
	}
	if (taken) {
		KeepOlder(history, key, std::move(taken->older));
	}
	updateButton();
	return true;
}

bool StashManager::applyStash(Data::ComposeStash &stash) {
	const auto privateReplyId = stash.privateReplyId;
	if (privateReplyId
		&& (stash.draft.reply.messageId == privateReplyId)
		&& !_data.session->ephemeralMessages().isEphemeralBotReply(
			privateReplyId)) {
		stash.draft.reply = {};
	}
	auto draft = stash.draft;
	const auto caption = (stash.hasFiles() && !_data.canSendTexts())
		? &stash.draft.textWithTags
		: nullptr;
	if (caption) {
		draft.textWithTags = {};
	}
	_data.apply({ .draft = std::move(draft), .forward = stash.forward });
	if (!stash.hasFiles()) {
		return true;
	}
	_openedBox = _data.openFiles(stash.files, caption);
	if (!_openedBox) {
		return false;
	}
	if (privateReplyId) {
		_openedBox->setStashedPrivateReplyId(privateReplyId);
	}
	if (!stash.pending.filesToProcess.empty()) {
		_openedBox->addFiles(std::move(stash.pending));
	}
	return true;
}

void StashManager::restore(
		not_null<History*> history,
		Data::DraftKey key,
		std::unique_ptr<Data::ComposeStash> stash,
		std::unique_ptr<Data::ComposeStash> kept) {
	_data.take();
	history->setComposeStash(key, std::move(stash));
	if (kept) {
		_data.apply(std::move(*kept));
	}
	updateButton();
}

void StashManager::remove() {
	if (const auto stash = current()) {
		_data.history()->setComposeStash(
			_data.key(),
			std::move(stash->older));
	}
	updateButton();
}

void StashManager::sendStashed(Api::SendOptions options) {
	const auto history = _data.history();
	const auto key = history ? _data.key() : Data::DraftKey::None();
	const auto stashed = key ? history->composeStash(key) : nullptr;
	if (!stashed || !_data.allowed() || !checkApplicable(*stashed)) {
		return;
	}
	auto kept = takeComposer();
	auto taken = history->takeComposeStash(key);
	const auto privateReplyId = taken->privateReplyId;
	_openedBox = nullptr;
	if (!applyStash(*taken)) {
		restore(history, key, std::move(taken), std::move(kept));
		return;
	}
	const auto hadBox = (_openedBox != nullptr);
	if (hadBox) {
		_openedBox->sendWithOptions(options);
	} else if (!privateReplyId
		|| (composerPrivateReplyId() == privateReplyId)) {
		_data.send(options);
	} else {
		restore(history, key, std::move(taken), std::move(kept));
		return;
	}
	if (kept) {
		const auto filesSent = hadBox && !_openedBox;
		if (filesSent) {
			_data.clearComposer();
		}
		// The sent files will still cancel the same reply or the same offer.
		const auto replyId = kept->draft.reply.messageId;
		const auto sameReply = filesSent
			&& replyId
			&& (replyId == taken->draft.reply.messageId);
		const auto sameOffer = filesSent
			&& kept->draft.suggest
			&& (kept->draft.suggest == taken->draft.suggest);
		if (_openedBox || _data.hasContent() || sameReply || sameOffer) {
			history->setComposeStash(key, std::move(kept));
		} else {
			_data.apply(std::move(*kept));
		}
	}
	KeepOlder(history, key, std::move(taken->older));
	updateButton();
}

void StashManager::setupBox(
		not_null<SendFilesBox*> box,
		Fn<void()> restoreText) {
	box->setStashCallbacks(
		crl::guard(this, [=] { return _data.allowed(); }),
		crl::guard(this, [=](SendFilesStashed &&stashed) {
			if (restoreText) {
				restoreText();
			}
			takeFromBox(std::move(stashed));
		}));
}

void StashManager::takeFromBox(SendFilesStashed &&stashed) {
	const auto history = _data.history();
	const auto key = history ? _data.key() : Data::DraftKey::None();
	if (!key) {
		return;
	}
	auto previous = history->takeComposeStash(key);
	auto result = std::make_unique<Data::ComposeStash>();
	const auto length = int(stashed.caption.text.size());
	result->draft = Data::Draft(
		stashed.caption,
		stashed.replyTo,
		_data.suggest(),
		MessageCursor(length, length, Ui::kQFixedMax),
		Data::WebPageDraft());
	result->pending.filesToProcess = base::take(stashed.list.filesToProcess);
	result->files = std::move(stashed.list);
	result->privateReplyId = stashed.privateReplyId;

	const auto topicRootId = key.topicRootId();
	const auto monoforumPeerId = key.monoforumPeerId();
	result->forward = history->forwardDraft(topicRootId, monoforumPeerId);
	if (!result->forward.ids.empty()) {
		history->setForwardDraft(topicRootId, monoforumPeerId, {});
	}
	_data.clearComposer();
	_data.session->api().saveCurrentDraftToCloud();
	history->setComposeStash(key, std::move(result));

	if (previous
		&& applicable(*previous)
		&& !_data.hasContent()
		&& !Core::App().passcodeLocked()) {
		if (applyStash(*previous)) {
			previous = base::take(previous->older);
		} else {
			_data.take();
		}
	}
	KeepOlder(history, key, std::move(previous));
	updateButton();
}

void StashManager::updateButton() {
	if (_data.buttons->ignoresVisibility()) {
		return;
	}
	const auto stash = current();
	_data.buttons->updateVisibility(
		CornerButtonType::Stash,
		stash && applicable(*stash));
}

} // namespace HistoryView::Controls
