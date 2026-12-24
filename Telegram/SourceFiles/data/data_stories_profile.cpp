/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "data/data_stories_profile.h"

#include "apiwrap.h"
#include "data/data_peer.h"
#include "data/data_session.h"
#include "data/data_stories.h"
#include "main/main_session.h"

namespace Data {

void StoryProfileChanges::stage(uint64 sequence, bool inProfile) {
	if (_edits.empty()) {
		_confirmed = !inProfile;
	}
	_edits.emplace(sequence, inProfile);
}

bool StoryProfileChanges::startRequest(uint64 sequence) {
	if (!_edits.contains(sequence)) {
		return false;
	} else if (_sent > sequence && _edits.contains(_sent)) {
		_edits.remove(sequence);
		return false;
	}
	_sent = sequence;
	return true;
}

bool StoryProfileChanges::finish(uint64 sequence, bool accepted) {
	const auto i = _edits.find(sequence);
	if (i == end(_edits)) {
		return false;
	} else if (accepted) {
		_confirmed = i->second;
		_edits.erase(begin(_edits), i + 1);
	} else {
		_edits.erase(i);
	}
	return true;
}

bool StoryProfileChanges::current() const {
	return _edits.empty() ? _confirmed : _edits.back().second;
}

int StoryProfileChanges::countDelta() const {
	return int(current()) - int(_confirmed);
}

bool StoryProfileChanges::empty() const {
	return _edits.empty();
}

bool Stories::profileValue(FullStoryId id, bool serverValue) const {
	const auto i = _profileChanges.find(id);
	return (i != end(_profileChanges))
		? i->second.current()
		: serverValue;
}

void Stories::setPinnedToTop(
		PeerId peerId,
		std::vector<StoryId> &&pinnedToTop) {
	const auto i = _saved.find(peerId);
	if (i == end(_saved) && pinnedToTop.empty()) {
		return;
	}
	auto &saved = (i == end(_saved)) ? _saved[peerId] : i->second;
	saved.pinOrder = std::move(pinnedToTop);
	refreshProfilePins(peerId);
}

void Stories::refreshProfilePins(PeerId peerId) {
	auto &saved = _saved[peerId];
	auto pinnedToTop = saved.pinOrder;
	std::erase_if(pinnedToTop, [=](StoryId id) {
		return !profileValue({ peerId, id }, true);
	});
	if (saved.ids.pinnedToTop != pinnedToTop) {
		for (const auto id : saved.ids.pinnedToTop) {
			if (!ranges::contains(pinnedToTop, id)) {
				if (const auto maybeStory = lookup({ peerId, id })) {
					(*maybeStory)->setPinnedToTop(false);
				}
			}
		}
		for (const auto id : pinnedToTop) {
			if (!ranges::contains(saved.ids.pinnedToTop, id)) {
				if (const auto maybeStory = lookup({ peerId, id })) {
					(*maybeStory)->setPinnedToTop(true);
				}
			}
		}
		saved.ids.pinnedToTop = std::move(pinnedToTop);
	}
}

Fn<void(bool)> Stories::stageInProfileList(
		std::vector<FullStoryId> ids,
		bool inProfile) {
	Expects(!ids.empty());

	const auto peer = _owner->peer(ids.front().peer);
	const auto sequence = ++_profileSequence;
	for (const auto &id : ids) {
		Expects(id.peer == peer->id);

		_profileChanges[id].stage(sequence, inProfile);
	}
	applyInProfileList(ids, inProfile);

	return [=, ids = std::move(ids)](bool commit) {
		const auto finish = [=](
				mtpRequestId requestId,
				const QVector<MTPint> &accepted) {
			auto &saved = _saved[peer->id];
			if (saved.toggleRequestId == requestId) {
				saved.toggleRequestId = 0;
			}
			finishProfileChange(ids, sequence, inProfile, accepted);
		};
		if (!commit) {
			finish(0, {});
			return;
		}
		auto list = QVector<MTPint>();
		list.reserve(ids.size());
		for (const auto &id : ids) {
			const auto i = _profileChanges.find(id);
			if (i != end(_profileChanges)
				&& i->second.startRequest(sequence)) {
				list.push_back(MTP_int(id.story));
			}
		}
		if (list.empty()) {
			return;
		}
		auto request = MTPstories_TogglePinned(
			peer->input(),
			MTP_vector(std::move(list)),
			MTP_bool(inProfile));
		auto &last = _saved[peer->id].toggleRequestId;
		last = session().api().request(
			std::move(request)
		).done([=](const MTPVector<MTPint> &result, mtpRequestId id) {
			finish(id, result.v);
		}).fail([=](const MTP::Error &, mtpRequestId id) {
			finish(id, {});
		}).afterRequest(last).send();
	};
}

void Stories::finishProfileChange(
		const std::vector<FullStoryId> &ids,
		uint64 sequence,
		bool inProfile,
		const QVector<MTPint> &accepted) {
	const auto peerId = ids.front().peer;
	auto &saved = _saved[peerId];
	auto restore = std::vector<FullStoryId>();
	auto pinsChanged = false;
	for (const auto &id : ids) {
		const auto i = _profileChanges.find(id);
		if (i == end(_profileChanges)) {
			continue;
		}
		auto &state = i->second;
		const auto was = state.current();
		const auto success = ranges::contains(accepted, id.story, &MTPint::v);
		if (!state.finish(sequence, success)) {
			continue;
		}
		if (success && !inProfile) {
			pinsChanged |= (std::erase(saved.pinOrder, id.story) != 0);
		}
		if (was != state.current()) {
			restore.push_back(id);
		}
		if (state.empty()) {
			_profileChanges.erase(i);
		}
	}
	if (!restore.empty()) {
		applyInProfileList(restore, !inProfile);
	} else if (pinsChanged) {
		refreshProfilePins(peerId);
		_albumIdsChanged.fire({ peerId, kStoriesAlbumIdSaved });
	}
	if (!accepted.empty() && saved.requestId) {
		session().api().request(base::take(saved.requestId)).cancel();
		albumIdsLoadMore(peerId, kStoriesAlbumIdSaved);
	}
}

} // namespace Data
