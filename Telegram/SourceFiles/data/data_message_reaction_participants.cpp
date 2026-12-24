/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "data/data_message_reaction_participants.h"

#include "data/data_session.h"
#include "history/history.h"
#include "history/history_item.h"

namespace Data {

ReactionParticipants *MessageReactions::participants() const {
	const auto &cache = _item->history()->owner().reactions()._participants;
	if (cache.empty()) {
		return nullptr;
	}
	const auto i = cache.find(_item);
	return (i != end(cache)) ? i->second.get() : nullptr;
}

void MessageReactions::clearParticipants() {
	auto &cache = _item->history()->owner().reactions()._participants;
	if (!cache.empty()) {
		cache.remove(_item);
	}
}

auto MessageReactions::reactionParticipants(const ReactionId &id) const
-> const std::vector<not_null<PeerData*>> & {
	static const auto kEmpty = std::vector<not_null<PeerData*>>();
	if (const auto data = participants()) {
		const auto i = data->entries.find(id);
		if (i != end(data->entries)) {
			return i->second.peers;
		}
	}
	return kEmpty;
}

auto MessageReactions::reactionParticipantsHandler(const ReactionId &filter)
-> Fn<void(const MTPDmessages_messageReactionsList&)> {
	auto count = 0;
	auto expected = 0;
	auto missing = false;
	for (const auto &reaction : _list) {
		if (reaction.id.paid()
			|| (count += reaction.count) > kMaxRecentUserpics) {
			return {};
		}
		if (filter.empty() || filter == reaction.id) {
			expected += reaction.count;
			const auto i = _recent.find(reaction.id);
			if (i == end(_recent) || i->second.size() != reaction.count) {
				missing = true;
			}
		}
	}
	auto &owner = _item->history()->owner();
	if (!missing || owner.reactions().sending(_item)) {
		return {};
	}
	auto &state = owner.reactions()._participants[_item];
	if (!state) {
		state = std::make_unique<ReactionParticipants>();
	}
	state->requested = crl::now();
	const auto weak = base::make_weak(state);
	const auto request = ++state->lastRequest;
	return [this, weak, filter, expected, request](
			const MTPDmessages_messageReactionsList &data) {
		if (const auto state = weak.get()) {
			applyParticipants(*state, data, filter, expected, request);
		}
	};
}

void MessageReactions::applyParticipants(
		ReactionParticipants &participants,
		const MTPDmessages_messageReactionsList &data,
		const ReactionId &filter,
		int expected,
		int request) {
	auto &owner = _item->history()->owner();
	using Parsed = base::flat_map<
		ReactionId,
		std::vector<not_null<PeerData*>>>;
	auto parsed = [&] {
		if (data.vnext_offset().has_value()
			|| data.vcount().v != data.vreactions().v.size()
			|| data.vcount().v != expected) {
			return Parsed();
		}
		auto result = Parsed();
		for (const auto &entry : data.vreactions().v) {
			const auto &vote = entry.data();
			const auto id = ReactionFromMTP(vote.vreaction());
			const auto peer = owner.peerLoaded(peerFromMTP(vote.vpeer_id()));
			if (!peer || (!filter.empty() && id != filter)) {
				return Parsed();
			}
			auto &peers = result[id];
			if (ranges::contains(peers, not_null<PeerData*>(peer))) {
				return Parsed();
			}
			peers.push_back(peer);
		}
		for (const auto &reaction : _list) {
			const auto &id = reaction.id;
			if (!filter.empty() && id != filter) {
				continue;
			}
			const auto i = result.find(id);
			if (i == end(result) || i->second.size() != reaction.count) {
				return Parsed();
			}
			if (const auto j = _recent.find(id); j != end(_recent)) {
				for (const auto &known : j->second) {
					if (!ranges::contains(i->second, known.peer)) {
						return Parsed();
					}
				}
			}
		}
		return result;
	}();
	auto changed = false;
	for (const auto &reaction : _list) {
		const auto &id = reaction.id;
		if (!filter.empty() && id != filter) {
			continue;
		}
		if (const auto i = _recent.find(id)
			; i != end(_recent) && i->second.size() == reaction.count) {
			continue;
		}
		auto &entry = participants.entries[id];
		if (entry.request > request) {
			continue;
		}
		entry.request = request;
		entry.updated = crl::now();
		auto &peers = parsed[id];
		if (entry.peers != peers) {
			entry.peers = std::move(peers);
			changed = true;
		}
	}
	if (changed) {
		owner.notifyItemDataChange(_item);
	}
}

} // namespace Data
