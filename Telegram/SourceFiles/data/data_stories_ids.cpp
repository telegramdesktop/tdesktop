/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "data/data_stories_ids.h"

#include "data/data_changes.h"
#include "data/data_peer.h"
#include "data/data_session.h"
#include "data/data_stories.h"
#include "main/main_session.h"
#include "ui/ui_utility.h"

namespace Data {

rpl::producer<StoriesIdsSlice> AlbumStoriesIds(
		not_null<PeerData*> peer,
		int albumId,
		StoryId aroundId,
		int limit) {
	return [=](auto consumer) {
		auto lifetime = rpl::lifetime();

		struct State {
			StoriesIdsSlice slice;
			base::has_weak_ptr guard;
			bool scheduled = false;
		};
		const auto state = lifetime.make_state<State>();

		const auto push = [=] {
			state->scheduled = false;

			const auto peerId = peer->id;
			const auto stories = &peer->owner().stories();
			if (!stories->albumIdsCountKnown(peerId, albumId)) {
				return;
			}
			const auto &loaded = stories->albumIds(peerId, albumId);
			const auto sorted = RespectingPinned(loaded);
			const auto count = stories->albumIdsCount(peerId, albumId);
			const auto i = ranges::find(sorted, aroundId);
			const auto from = (i != end(sorted)) ? int(i - begin(sorted)) : 0;
			// The center may be deleted while the list is shown far below it.
			const auto till = std::max(from + limit, state->slice.size());
			if (till > int(sorted.size())) {
				stories->albumIdsLoadMore(peerId, albumId);
			}
			const auto added = std::min(till, int(sorted.size()));
			// Grid columns and reorder positions count from the first story.
			state->slice = StoriesIdsSlice(
				std::vector<StoryId>(begin(sorted), begin(sorted) + added),
				count,
				count - added,
				0);
			consumer.put_next_copy(state->slice);
		};
		const auto schedule = [=] {
			if (state->scheduled) {
				return;
			}
			state->scheduled = true;
			Ui::PostponeCall(&state->guard, [=] {
				if (state->scheduled) {
					push();
				}
			});
		};

		const auto peerId = peer->id;
		const auto stories = &peer->owner().stories();
		stories->albumIdsChanged(
		) | rpl::filter(
			rpl::mappers::_1 == Data::StoryAlbumIdsKey{ peerId, albumId }
		) | rpl::on_next(schedule, lifetime);

		if (!stories->albumIdsCountKnown(peerId, albumId)) {
			stories->albumIdsLoadMore(peerId, albumId);
		}

		push();

		return lifetime;
	};
}

} // namespace Data
