/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "media/stories/media_stories_undo.h"

#include "apiwrap.h"
#include "chat_helpers/compose/compose_show.h"
#include "data/data_peer.h"
#include "data/data_session.h"
#include "data/data_stories.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "window/window_undo_toast.h"

namespace Media::Stories {
namespace {

[[nodiscard]] TextWithEntities ToggleText(
		bool channel,
		int count,
		bool inProfile) {
	if (inProfile) {
		auto title = (count == 1)
			? (channel
				? tr::lng_stories_channel_save_done
				: tr::lng_stories_save_done)(tr::now, tr::bold)
			: (channel
				? tr::lng_stories_channel_save_done_many
				: tr::lng_stories_save_done_many)(
					tr::now,
					lt_count,
					count,
					tr::bold);
		return title.append('\n').append((channel
			? tr::lng_stories_channel_save_done_about
			: tr::lng_stories_save_done_about)(tr::now));
	}
	return (count == 1)
		? (channel
			? tr::lng_stories_channel_archive_done
			: tr::lng_stories_archive_done)(tr::now, tr::marked)
		: (channel
			? tr::lng_stories_channel_archive_done_many
			: tr::lng_stories_archive_done_many)(
				tr::now,
				lt_count,
				count,
				tr::marked);
}

} // namespace

void ToggleInProfileWithUndo(
		not_null<Main::Session*> session,
		std::vector<FullStoryId> ids,
		bool inProfile,
		QWidget *source) {
	Expects(!ids.empty());

	const auto parent = QPointer<QWidget>(source);
	const auto stories = &session->data().stories();
	const auto peer = ids.front().peer;
	std::erase_if(ids, [=](FullStoryId id) {
		const auto story = stories->lookup(id);
		return id.peer != peer
			|| !story
			|| (*story)->inProfile() == inProfile;
	});
	if (ids.empty()) {
		return;
	}
	stories->applyInProfileList(ids, inProfile);
	auto action = Window::UndoAction{
		.text = ToggleText(peerIsChannel(peer), ids.size(), inProfile),
		.commit = [=] { stories->toggleInProfileList(ids, inProfile); },
		.undo = [=] { stories->applyInProfileList(ids, !inProfile); },
		.duration = Data::Stories::kInProfileToastDuration,
	};
	Window::ShowUndoToast(
		session,
		std::move(action),
		(parent && parent->isVisible()) ? parent.data() : nullptr);
}

void OfferAlbumUndo(
		std::shared_ptr<ChatHelpers::Show> show,
		const Data::StoryAlbumUpdate &changes) {
	const auto session = &changes.peer->session();
	const auto undo = [=] {
		const auto api = &session->api();
		auto ids = QVector<MTPint>();
		for (const auto &id : changes.removed) {
			ids.push_back(MTP_int(id));
		}
		using Flag = MTPstories_UpdateAlbum::Flag;
		auto request = MTPstories_UpdateAlbum(
			MTP_flags(Flag::f_add_stories),
			changes.peer->input(),
			MTP_int(changes.albumId),
			MTPstring(),
			MTPVector<MTPint>(),
			MTP_vector<MTPint>(std::move(ids)),
			MTPVector<MTPint>());
		api->request(std::move(request)).done([=] {
			session->data().stories().notifyAlbumUpdate({
				.peer = changes.peer,
				.albumId = changes.albumId,
				.added = changes.removed,
			});
		}).fail([=](const MTP::Error &error) {
			MTP::ShowErrorFallback(show, error);
		}).send();
	};
	auto action = Window::UndoAction{
		.text = tr::lng_undo_stories_album(
			tr::now,
			lt_count,
			changes.removed.size(),
			tr::marked),
		.undo = undo,
	};
	Window::ShowUndoToast(
		session,
		std::move(action),
		show->valid() ? show->toastParent().get() : nullptr);
}

} // namespace Media::Stories
