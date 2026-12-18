#include "secret_chats/secret_chats_chat_metadata.h"

#include "base/call_delayed.h"
#include "data/data_chat_filters.h"
#include "data/data_folder.h"
#include "data/data_secret_chat.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "history/history.h"
#include "main/main_session.h"
#include "secret_chats/secret_chats_chat.h"
#include "secret_chats/secret_chats_instance.h"

namespace SecretChats {
namespace {

[[nodiscard]] std::optional<StoredNotifySound> StoredSound(
		const std::optional<Data::NotifySound> &sound) {
	if (!sound) {
		return std::nullopt;
	}
	return StoredNotifySound{
		.title = sound->title,
		.data = sound->data,
		.id = sound->id,
		.none = sound->none,
	};
}

} // namespace

void Chat::captureUserSnapshot() {
	capture(Metadata::User);
}

void Chat::captureNotifySettings() {
	capture(Metadata::Notifications);
}

void Chat::captureFolder() {
	capture(Metadata::Folder);
}

void Chat::capturePinned() {
	capture(Metadata::Pinned);
}

void Chat::captureFilterPins() {
	if (_filterPinsRestored) {
		capture(Metadata::FilterPins);
	}
}

void Chat::capture(Metadata field) {
	const auto pending = !_metadataChanges.empty();
	_metadataChanges.emplace(field);
	if (!pending) {
		post([=] { return saveMetadata(); });
	}
}

Task<> Chat::saveMetadata() {
	const auto changes = base::take(_metadataChanges);
	auto next = _state;
	const auto wipe = gsl::finally([&] { WipeState(next); });
	if (changes.contains(Metadata::User)) {
		const auto user = this->user();
		if (user->isMinimalLoaded()) {
			if (user->accessHash()) {
				next.userAccessHash = user->accessHash();
			}
			next.userFirstName = user->firstName;
			next.userLastName = user->lastName;
		}
	}
	if (changes.contains(Metadata::Notifications)) {
		const auto &notify = _peer->notify();
		if (!notify.settingsUnknown()) {
			next.notifyKnown = true;
			next.notifyMuteUntil = notify.muteUntil();
			next.notifySound = StoredSound(notify.sound());
		}
	}
	if (changes.contains(Metadata::Folder)) {
		next.folderId = history()->folder() ? qint32(Data::Folder::kId) : 0;
	}
	if (changes.contains(Metadata::Pinned)) {
		next.pinned = history()->isPinnedDialog(FilterId());
	}
	if (changes.contains(Metadata::FilterPins)) {
		next.filterPins.clear();
		for (const auto &filter : session().data().chatsFilters().list()) {
			if (filter.id() && history()->isPinnedDialog(filter.id())) {
				next.filterPins.push_back(filter.id());
			}
		}
	}
	if (next.userAccessHash == _state.userAccessHash
		&& next.userFirstName == _state.userFirstName
		&& next.userLastName == _state.userLastName
		&& next.notifyKnown == _state.notifyKnown
		&& next.notifyMuteUntil == _state.notifyMuteUntil
		&& next.notifySound == _state.notifySound
		&& next.folderId == _state.folderId
		&& next.pinned == _state.pinned
		&& next.filterPins == _state.filterPins) {
		co_return;
	}
	if (co_await _owner->saveState(next)) {
		std::swap(_state, next);
	} else {
		base::call_delayed(1000, [weak = base::make_weak(this), changes] {
			if (weak) {
				for (const auto field : changes) {
					weak->capture(field);
				}
			}
		});
	}
}

} // namespace SecretChats
