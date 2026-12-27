/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "info/profile/info_profile_chat_photos.h"

#include "data/data_changes.h"
#include "data/data_chat.h"
#include "data/data_media_types.h"
#include "data/data_session.h"
#include "data/data_shared_media.h"
#include "history/history_item.h"
#include "main/main_session.h"
#include "window/window_session_controller.h"

namespace Info::Profile {

rpl::producer<FullMsgId> PreviousChatPhotoValue(not_null<PeerData*> peer) {
	using Flag = Data::PeerUpdate::Flag;
	return peer->session().changes().peerFlagsValue(
		peer,
		Flag::Photo | Flag::Migration
	) | rpl::map([=]()
			-> rpl::producer<FullMsgId> {
		if (peer->hasUserpic() || peer->userpicPhotoUnknown()) {
			return rpl::single(FullMsgId());
		}
		const auto migrated = peer->migrateFrom();
		const auto key = SparseIdsMergedSlice::Key(
			peer->id,
			MsgId(),
			PeerId(),
			migrated ? migrated->id : PeerId(),
			ServerMaxMsgId - 1);
		return SharedMediaMergedViewer(
			&peer->session(),
			{ key, Storage::SharedMediaType::ChatPhoto },
			1,
			0
		) | rpl::map([](const SparseIdsMergedSlice &slice) {
			return slice.size() ? slice[slice.size() - 1] : FullMsgId();
		});
	}) | rpl::flatten_latest() | rpl::distinct_until_changed();
}

void OpenChatPhoto(
		not_null<Window::SessionController*> controller,
		FullMsgId id) {
	const auto item = controller->session().data().message(id);
	const auto media = item ? item->media() : nullptr;
	if (const auto photo = media ? media->photo() : nullptr) {
		controller->openPhoto(photo, { id });
	}
}

} // namespace Info::Profile
