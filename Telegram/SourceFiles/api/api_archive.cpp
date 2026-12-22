/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "api/api_archive.h"

#include "history/history.h"

namespace Api {

MTPUpdates FilterArchiveUpdates(
		const MTPUpdates &updates,
		const std::vector<not_null<History*>> &histories,
		bool archived) {
	auto reversed = base::flat_set<PeerId>();
	for (const auto &history : histories) {
		if (bool(history->folder()) != archived) {
			reversed.emplace(history->peer->id);
		}
	}
	if (reversed.empty()) {
		return updates;
	}
	const auto filter = [&](const MTPUpdate &update) -> MTPUpdate {
		if (update.type() != mtpc_updateFolderPeers) {
			return update;
		}
		const auto &data = update.c_updateFolderPeers();
		auto peers = data.vfolder_peers().v;
		peers.removeIf([&](const MTPFolderPeer &entry) {
			return reversed.contains(peerFromMTP(entry.data().vpeer()));
		});
		return MTP_updateFolderPeers(
			MTP_vector(std::move(peers)),
			data.vpts(),
			data.vpts_count());
	};
	const auto list = [&](const MTPVector<MTPUpdate> &list) {
		auto result = list.v;
		for (auto &update : result) {
			update = filter(update);
		}
		return MTP_vector(std::move(result));
	};
	return updates.match([&](const MTPDupdateShort &data) -> MTPUpdates {
		return MTP_updateShort(filter(data.vupdate()), data.vdate());
	}, [&](const MTPDupdates &data) -> MTPUpdates {
		return MTP_updates(
			list(data.vupdates()),
			data.vusers(),
			data.vchats(),
			data.vdate(),
			data.vseq());
	}, [&](const MTPDupdatesCombined &data) -> MTPUpdates {
		return MTP_updatesCombined(
			list(data.vupdates()),
			data.vusers(),
			data.vchats(),
			data.vdate(),
			data.vseq_start(),
			data.vseq());
	}, [&](const auto &) { return updates; });
}

} // namespace Api
