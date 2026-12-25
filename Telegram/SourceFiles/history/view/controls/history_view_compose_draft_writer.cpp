/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/controls/history_view_compose_draft_writer.h"

#include "history/history.h"
#include "main/main_session.h"
#include "storage/storage_account.h"
#include "window/window_separate_id.h"
#include "window/window_session_controller.h"

namespace HistoryView::Controls {
namespace {

[[nodiscard]] Data::DraftKey SharedKey(const DraftBinding &binding) {
	const auto key = Data::DraftKey::Local(
		binding.topicRootId,
		binding.monoforumPeerId);
	return (binding.history
		&& (binding.normal == key)
		&& (binding.monoforumPeerId
			|| (binding.topicRootId && binding.history->isForum())))
		? key
		: Data::DraftKey::None();
}

[[nodiscard]] const void *Owner(
		const DraftBinding &binding,
		Data::DraftKey key) {
	return binding.history->session().local().draftSourceOwner(
		binding.history,
		key);
}

} // namespace

bool DraftWriter::writes(const DraftBinding &binding) const {
	const auto key = SharedKey(binding);
	return !key
		|| (binding.current != key)
		|| (Owner(binding, key) == this);
}

Data::Thread *DraftWriter::ownedThread(const DraftBinding &binding) const {
	const auto key = SharedKey(binding);
	return (key && (Owner(binding, key) == this))
		? binding.history->threadFor(
			binding.topicRootId,
			binding.monoforumPeerId)
		: nullptr;
}

bool DraftWriter::loadsReleased(
		const DraftBinding &binding,
		not_null<Dialogs::Entry*> entry) const {
	const auto key = SharedKey(binding);
	return key
		&& (binding.current == key)
		&& (binding.history->threadFor(
			binding.topicRootId,
			binding.monoforumPeerId) == entry.get())
		&& !Owner(binding, key);
}

bool DraftWriter::take(const DraftBinding &binding, bool onlyFree) {
	const auto key = SharedKey(binding);
	if (!key || (binding.current != key)) {
		return false;
	}
	const auto owner = Owner(binding, key);
	if ((owner == this) || (owner && onlyFree)) {
		return false;
	}
	_renewHistory = binding.history;
	_renewKey = key;
	return true;
}

bool DraftWriter::unregisters(const DraftBinding &binding) {
	const auto key = SharedKey(binding);
	if (!key) {
		return true;
	} else if (Owner(binding, key) != this) {
		return false;
	}
	_renewHistory = binding.history;
	_renewKey = key;
	return true;
}

bool DraftWriter::registers(const DraftBinding &binding) {
	const auto renewHistory = base::take(_renewHistory);
	const auto renewKey = std::exchange(_renewKey, Data::DraftKey::None());
	const auto key = SharedKey(binding);
	return !key
		|| (binding.current != key)
		|| ((renewHistory == binding.history) && (renewKey == key));
}

bool NormalDraftFree(
		const DraftBinding &binding,
		Window::SessionController *window) {
	if (!binding.history
		|| !window
		|| !binding.normal
		|| (binding.current != binding.normal)
		|| Owner(binding, binding.normal)) {
		return false;
	}
	const auto &windows = binding.history->session().windows();
	return ranges::none_of(windows, [&](const auto &other) {
		// A shared media window never reports its chat as the active one.
		const auto media = (other->windowId().type
			== Window::SeparateType::SharedMedia);
		const auto chat = media
			? other->dialogsEntryStateCurrent().key
			: other->activeChatCurrent();
		return (other != window) && (chat.owningHistory() == binding.history);
	});
}

bool SavesThroughHistory(
		const DraftBinding &binding,
		Window::SessionController *window) {
	return ((binding.normal == Data::DraftKey::Scheduled())
		|| (binding.normal == Data::DraftKey::WelcomeMessages()))
		&& NormalDraftFree(binding, window);
}

} // namespace HistoryView::Controls
