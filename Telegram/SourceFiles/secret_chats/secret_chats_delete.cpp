#include "secret_chats/secret_chats_delete.h"

#include "data/data_secret_chat.h"
#include "data/data_session.h"
#include "history/history_item.h"
#include "main/main_session.h"
#include "secret_chats/secret_chats_chat.h"
#include "secret_chats/secret_chats_instance.h"
#include "storage/storage_account.h"

namespace SecretChats {

Storage::DeletionResult Chat::deleteMessages(
	const std::vector<int64> &msgIds) {
	auto targets = std::vector<Storage::details::DeletionTarget>();
	for (const auto msgId : msgIds) {
		if (const auto index = ensureHead(msgId); index >= 0) {
			const auto &record = _history[index];
			targets.push_back({ record.msgId, record.randomId });
		}
	}
	return deleteRecords(
		Deletion::Request(
			id().bare,
			Storage::details::DeletionOrigin::User,
			std::move(targets),
			session().local().secretChatDeletionTargets(id(), msgIds, {})));
}

Storage::DeletionResult Chat::applyDeleteMessages(
		const QVector<MTPlong> &randomIds,
		Storage::details::InboundDeletionWitness witness) {
	auto request = Deletion::PeerRequest(
		id().bare,
		randomIds,
		witness,
		[&](std::span<const uint64> batch, int64 first) {
			return queryHeads({
				.filter = HeadFilter::RandomId,
				.first = first,
				.randomIds = batch,
				.limit = Deletion::kPageLimit,
			});
		},
		[&](HistoryRecord &&record) { return cacheHead(std::move(record)); },
		[&](const std::vector<uint64> &ids) {
			return session().local().secretChatDeletionTargets(id(), {}, ids);
		});
	return request
		? deleteRecords(std::move(*request))
		: Storage::DeletionResult();
}

Storage::DeletionResult Chat::deleteRecords(
		Storage::details::PendingDeletion request) {
	const auto &targets = request.targets;
	auto indexes = std::vector<int>();
	indexes.reserve(std::min(targets.size(), std::size_t{ 256 }));
	for (const auto &target : targets) {
		const auto record = cachedHead(target.msgId);
		if (!record || record->randomId != target.randomId) {
			continue;
		}
		indexes.push_back(int(record - _history.data()));
		if (indexes.size() == 256) {
			ensureExpiredMediaFiles(indexes);
			indexes.clear();
		}
	}
	ensureExpiredMediaFiles(indexes);
	const auto result = beginDeletion(request);
	if (result.token == Storage::details::DeletionToken()
		&& !result.accepted()) {
		return result;
	}
	if (result.accepted()) {
		scrubDeletedRecords(targets);
	}
	_owner->finishDeletion(
		result,
		request.origin == Storage::details::DeletionOrigin::User);
	return result.token == Storage::details::DeletionToken()
		? result
		: session().local().secretChatDeletionProgress(result.token);
}

void Chat::scrubDeletedRecords(
		const std::vector<
			Storage::details::DeletionTarget> &targets) {
	for (const auto &target : targets) {
		if (ranges::contains(_pendingScrub, target, &PendingScrub::target)) {
			continue;
		}
		const auto record = cachedHead(target.msgId);
		_pendingScrub.push_back({
			.target = target,
			.file = (record && record->randomId == target.randomId)
				? record->file
				: EnvelopeFile(),
		});
	}
	continueScrubDeletedRecords();
}

void Chat::continueScrubDeletedRecords() {
	if (_scrubbing) {
		return;
	}
	_scrubbing = true;
	const auto scrubGuard = gsl::finally([&] { _scrubbing = false; });
	const auto wasDematerializing = _dematerializing;
	const auto wasMaterializing = _materializing;
	_dematerializing = _materializing = true;
	const auto flagsGuard = gsl::finally([&] {
		_dematerializing = wasDematerializing;
		_materializing = wasMaterializing;
	});
	const auto count = std::min(_pendingScrub.size(), std::size_t{ 256 });
	const auto batch = std::vector<PendingScrub>(
		begin(_pendingScrub),
		begin(_pendingScrub) + count);
	_pendingScrub.erase(begin(_pendingScrub), begin(_pendingScrub) + count);
	for (const auto &pending : batch) {
		const auto target = pending.target;
		cancelPendingUpload(target.msgId);
		auto record = HistoryRecord();
		record.msgId = target.msgId;
		record.randomId = target.randomId;
		record.file = pending.file;
		scrubRecordMedia(record);
		if (const auto item = session().data().message(
			_peer->id,
			MsgId(target.msgId))) {
			item->destroy();
		}
		const auto i = ranges::find(
			_history,
			target.msgId,
			&HistoryRecord::msgId);
		if (i != end(_history) && i->randomId == target.randomId) {
			_randomIdToMsgId.remove(i->randomId);
			WipeRecord(*i);
			eraseRecordAt(int(i - begin(_history)));
		}
	}
	_dematerializing = wasDematerializing;
	_materializing = wasMaterializing;
	if (!_pendingScrub.empty()) {
		if (!_scrubScheduled) {
			_scrubScheduled = true;
			crl::on_main([weak = base::make_weak(this)] {
				if (weak && weak->_scrubScheduled) {
					weak->_scrubScheduled = false;
					weak->continueScrubDeletedRecords();
				}
			});
		}
		return;
	}
	invalidateSearchCache();
	ensurePreviewMaterialized();
	applyHistoryCounts();
}

bool Chat::sendDeletionAction(
		const Storage::details::PendingDeletion &request) {
	const auto action = Deletion::Action(request, id().bare, _state.state);
	return action
		&& sendServiceAction(
			*action,
			nullptr,
			[&] { return session().local().consumePeerDeletion(request); });
}

} // namespace SecretChats
