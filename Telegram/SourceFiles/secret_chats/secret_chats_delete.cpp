#include "secret_chats/secret_chats_delete.h"

#include "data/data_secret_chat.h"
#include "data/data_session.h"
#include "history/history_item.h"
#include "main/main_session.h"
#include "secret_chats/secret_chats_chat.h"
#include "secret_chats/secret_chats_instance.h"
#include "storage/storage_account.h"


namespace SecretChats {

std::vector<HistoryRecord>::iterator FindDeletionRecord(
		std::vector<HistoryRecord> &history,
		int64 msgId) {
	return ranges::find(history, msgId, &HistoryRecord::msgId);
}

Storage::DeletionResult Chat::deleteMessages(
	const std::vector<int64> &msgIds) {
	auto targets = std::vector<Storage::details::DeletionTarget>();
	for (const auto msgId : msgIds) {
		const auto i = FindDeletionRecord(_history, msgId);
		if (i != end(_history)) {
			targets.push_back({ i->msgId, i->randomId });
		}
	}
	for (const auto &pending : session().local().secretChatDeletions(
		id())) {
		for (const auto &target : pending.targets) {
			if (ranges::contains(msgIds, target.msgId)) {
				targets.push_back(target);
			}
		}
	}
	return deleteRecords(
		std::move(targets),
		Storage::details::DeletionOrigin::User,
		{});
}

Storage::DeletionResult Chat::applyDeleteMessages(
		const QVector<MTPlong> &randomIds,
		std::optional<
			Storage::details::InboundDeletionWitness> witness) {
	auto targets = std::vector<Storage::details::DeletionTarget>();
	const auto matches = [&](uint64 randomId) {
		return ranges::any_of(
			randomIds,
			[&](const auto &id) {
			return uint64(id.v) == randomId;
		});
	};
	for (const auto &record : _history) {
		if (matches(record.randomId)) {
			targets.push_back({ record.msgId, record.randomId });
		}
	}
	for (const auto &pending : session().local().secretChatDeletions(
		id())) {
		for (const auto &target : pending.targets) {
			if (matches(target.randomId)) {
				targets.push_back(target);
			}
		}
	}
	if (!witness) {
		const auto &storage = session().local();
		const auto deletions = storage.secretChatDeletions(id());
		for (const auto &pending : deletions) {
			if (pending.origin
				== Storage::details::DeletionOrigin::Peer
				&& ranges::all_of(
					pending.targets,
					[&](const auto &target) {
					return matches(target.randomId);
				})) {
				witness = pending.inbound;
				break;
			}
		}
		if (!witness) {
			witness = Storage::details::InboundDeletionWitness{
				allocateRandomId(),
				0
			};
		}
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
	ensureExpiredMediaPayloads();
	for (const auto &target : targets) {
		const auto i = ranges::find(
			_history,
			target.msgId,
			&HistoryRecord::msgId);
		if (i != end(_history)) {
			ensurePayloadAt(int(i - begin(_history)));
		}
	}
	const auto result = session().local().beginSecretChatDeletion(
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
	scrubDeletedRecords(targets);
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
	const auto wasDematerializing = _dematerializing;
	const auto wasMaterializing = _materializing;
	_dematerializing = _materializing = true;
	const auto guard = gsl::finally([&] {
		_dematerializing = wasDematerializing;
		_materializing = wasMaterializing;
	});
	for (const auto &target : targets) {
		forgetPendingUpload(target.msgId);
		auto i = ranges::find(
			_history,
			target.msgId,
			&HistoryRecord::msgId);
		if (i == end(_history) || i->randomId != target.randomId) {
			continue;
		}
		scrubRecordMedia(*i);
		if (const auto item = session().data().message(
			_peer->id,
			MsgId(target.msgId))) {
			item->destroy();
		}
		i = ranges::find(
			_history,
			target.msgId,
			&HistoryRecord::msgId);
		if (i != end(_history)) {
			_randomIdToMsgId.remove(i->randomId);
			WipeRecord(*i);
			eraseRecordAt(int(i - begin(_history)));
		}
		dropSearchSlot(target.msgId);
	}
	invalidateSearchCache();
	_dematerializing = wasDematerializing;
	_materializing = wasMaterializing;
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
