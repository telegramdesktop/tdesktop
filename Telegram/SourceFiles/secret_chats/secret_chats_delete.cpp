#include "secret_chats/secret_chats_delete.h"

#include "data/data_secret_chat.h"
#include "data/data_session.h"
#include "history/history_item.h"
#include "main/main_session.h"
#include "secret_chats/secret_chats_chat.h"
#include "secret_chats/secret_chats_instance.h"
#include "storage/storage_account.h"

namespace SecretChats {

Task<Storage::DeletionResult> Chat::deleteMessages(
	const std::vector<int64> &msgIds) {
	constexpr auto kPage = 256;
	auto targets = std::vector<Storage::details::DeletionTarget>();
	auto missing = std::vector<qint64>();
	for (const auto msgId : msgIds) {
		if (const auto record = cachedHead(msgId)) {
			targets.push_back({ record->msgId, record->randomId });
		} else {
			missing.push_back(msgId);
		}
	}
	for (auto i = 0; i < int(missing.size()); i += kPage) {
		const auto end = std::min(int(missing.size()), i + kPage);
		auto rows = co_await queryHeads({
			.messageIds = { missing.begin() + i, missing.begin() + end },
			.limit = end - i,
		});
		if (!rows) {
			co_return {};
		}
		for (auto &record : *rows) {
			targets.push_back({ record.msgId, record.randomId });
			(void)cacheHead(std::move(record));
		}
	}
	co_return co_await deleteRecords(
		Deletion::Request(
			id().bare,
			Storage::details::DeletionOrigin::User,
			std::move(targets),
			session().local().secretChatDeletionTargets(id(), msgIds, {})));
}

Task<Storage::DeletionResult> Chat::applyDeleteMessages(
		const QVector<MTPlong> &randomIds,
		Storage::details::InboundDeletionWitness witness) {
	auto request = co_await Deletion::PeerRequest(
		id().bare,
		randomIds,
		witness,
		[&](std::span<const uint64> batch, int64 first)
			-> Task<std::optional<Deletion::Heads>> {
			co_return co_await queryHeads({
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
	if (!request) {
		co_return {};
	}
	co_return co_await deleteRecords(std::move(*request));
}

Task<Storage::DeletionResult> Chat::deleteRecords(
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
			co_await ensureExpiredMediaFiles(indexes);
			indexes.clear();
		}
	}
	co_await ensureExpiredMediaFiles(indexes);
	const auto result = co_await beginDeletion(request);
	if (result.token == Storage::details::DeletionToken()
		&& !result.accepted()) {
		co_return result;
	}
	if (result.accepted()) {
		invalidateViews();
		co_await scrubDeletedRecords(targets);
	}
	co_await _owner->finishDeletion(
		result,
		request.origin == Storage::details::DeletionOrigin::User);
	co_return result.token == Storage::details::DeletionToken()
		? result
		: session().local().secretChatDeletionProgress(result.token);
}

Task<> Chat::scrubDeletedRecords(
		const std::vector<
			Storage::details::DeletionTarget> &targets) {
	for (const auto &target : targets) {
		_previewDeadlines.remove(target.msgId);
		if (!_scrubbingIds.emplace(target.msgId).second) {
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
	co_await continueScrubDeletedRecords();
}

void Chat::compactRecords(const std::vector<int64> &ids) {
	if (ids.empty()) {
		return;
	}
	_evictValid = false;
	auto keptBefore = 0;
	auto keptInside = 0;
	auto next = begin(ids);
	auto out = 0;
	for (auto index = 0; index != int(_history.size()); ++index) {
		auto &record = _history[index];
		while (next != end(ids) && *next < record.msgId) {
			++next;
		}
		if (next != end(ids) && record.msgId == *next) {
			++next;
			_previewDeadlines.remove(record.msgId);
			_randomIdToMsgId.remove(record.randomId);
			WipeRecord(record);
			continue;
		}
		if (index < _windowLo) {
			++keptBefore;
		} else if (index <= _windowHi && _windowLo >= 0) {
			++keptInside;
		}
		if (out != index) {
			_history[out] = std::move(record);
		}
		++out;
	}
	_history.resize(out);
	_windowLo = keptInside ? keptBefore : -1;
	_windowHi = keptInside ? keptBefore + keptInside - 1 : -1;
}

Task<> Chat::continueScrubDeletedRecords() {
	if (_scrubbing) {
		co_return;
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
	auto erased = std::vector<int64>();
	erased.reserve(batch.size());
	for (const auto &pending : batch) {
		const auto target = pending.target;
		const auto cached = cachedHead(target.msgId);
		if (cached && cached->randomId != target.randomId) {
			continue;
		}
		if (cached) {
			erased.push_back(target.msgId);
		}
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
	}
	ranges::sort(erased);
	compactRecords(erased);
	for (const auto &pending : batch) {
		_scrubbingIds.erase(pending.target.msgId);
	}
	_dematerializing = wasDematerializing;
	_materializing = wasMaterializing;
	if (!_pendingScrub.empty()) {
		if (!_scrubScheduled) {
			_scrubScheduled = true;
			crl::on_main([weak = base::make_weak(this)] {
				if (weak && weak->_scrubScheduled) {
					weak->_scrubScheduled = false;
					weak->post([=] {
						return weak->continueScrubDeletedRecords();
					});
				}
			});
		}
		co_return;
	}
	invalidateSearchCache();
	co_await ensurePreviewMaterialized();
	co_await applyHistoryCounts();
}

Task<bool> Chat::sendDeletionAction(
		const Storage::details::PendingDeletion &request) {
	const auto action = Deletion::Action(request, id().bare, _state.state);
	if (!action) {
		co_return false;
	}
	co_return co_await sendServiceAction(
		*action,
		nullptr,
		[&]() -> Task<bool> {
			co_return co_await session().local().consumePeerDeletion(request);
		});
}

} // namespace SecretChats
