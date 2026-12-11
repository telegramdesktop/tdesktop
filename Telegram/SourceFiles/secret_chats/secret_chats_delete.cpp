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
	for (const auto &target : session().local().secretChatDeletionTargets(
		id(),
		msgIds,
		{})) {
		targets.push_back(target);
	}
	return deleteRecords(
		std::move(targets),
		Storage::details::DeletionOrigin::User,
		{});
}

Storage::DeletionResult Chat::applyDeleteMessages(
		const QVector<MTPlong> &randomIds,
		Storage::details::InboundDeletionWitness witness) {
	auto targets = std::vector<Storage::details::DeletionTarget>();
	for (const auto &randomId : randomIds) {
		if (!randomId.v) {
			continue;
		}
		constexpr auto kPageLimit = 1024;
		auto first = int64(1);
		while (true) {
			auto records = queryHeads({
				.filter = HeadFilter::RandomId,
				.first = first,
				.randomId = uint64(randomId.v),
				.limit = kPageLimit,
			});
			if (!records) {
				return {};
			} else if (records->empty()) {
				break;
			}
			const auto last = records->back().msgId;
			for (auto &record : *records) {
				if (record.randomId == uint64(randomId.v)) {
					targets.push_back({ record.msgId, record.randomId });
					(void)cacheHead(std::move(record));
				}
			}
			first = last + 1;
		}
	}
	auto wantedRandomIds = std::vector<quint64>();
	for (const auto &randomId : randomIds) {
		if (randomId.v) {
			wantedRandomIds.push_back(uint64(randomId.v));
		}
	}
	for (const auto &target : session().local().secretChatDeletionTargets(
		id(),
		{},
		wantedRandomIds)) {
		targets.push_back(target);
	}
	return deleteRecords(
		std::move(targets),
		Storage::details::DeletionOrigin::Peer,
		witness);
}

Storage::DeletionResult Chat::deleteRecords(
		std::vector<Storage::details::DeletionTarget> targets,
		Storage::details::DeletionOrigin origin,
		std::optional<
			Storage::details::InboundDeletionWitness> witness) {
	ranges::sort(targets);
	targets.erase(
		std::unique(targets.begin(), targets.end()),
		targets.end());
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
	const auto result = beginDeletion(
		{
			.chatId = id().bare,
			.origin = origin,
			.inbound = witness,
			.targets = targets,
		},
		origin == Storage::details::DeletionOrigin::User
		&& _state.state == State::Ready);
	if (result.token == Storage::details::DeletionToken()
		&& !result.accepted()) {
		return result;
	}
	if (result.accepted()) {
		scrubDeletedRecords(targets);
	}
	_owner->finishDeletion(
		result,
		origin == Storage::details::DeletionOrigin::User);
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
	if (_state.state != State::Ready || request.chatId != id().bare)
		return false;
	auto randomIds = QVector<MTPlong>();
	randomIds.reserve(request.targets.size());
	for (const auto &target : request.targets) randomIds.push_back(
		MTP_long(target.randomId));
	return
		sendServiceAction(
			SecretApi::MTP_decryptedMessageActionDeleteMessages(
		MTP_vector<MTPlong>(randomIds)),
			nullptr,
			[&] {
		return session().local().consumePeerDeletion(request);
	});
}

} // namespace SecretChats
