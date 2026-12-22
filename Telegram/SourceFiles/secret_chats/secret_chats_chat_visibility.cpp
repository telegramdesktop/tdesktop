#include "secret_chats/secret_chats_chat_visibility.h"

#include "base/unixtime.h"
#include "core/application.h"
#include "data/data_secret_chat.h"
#include "data/data_session.h"
#include "history/history.h"
#include "history/history_item.h"
#include "main/main_session.h"
#include "secret_chats/secret_chats_chat.h"
#include "secret_chats/secret_chats_instance.h"
#include "secret_chats/secret_chats_lifetime.h"
#include "storage/storage_account.h"

namespace SecretChats {

void Instance::requestHistoryDeletion(
		not_null<SecretChatData*> peer,
		bool justClear,
		bool revoke,
		Fn<void(bool)> done) {
	const auto chat = chatByRawId(peer->rawId());
	if (!chat) {
		done(false);
		return;
	}
	const auto weak = base::make_weak(chat);
	const auto raw = peer->rawId();
	const auto removeBoth = !justClear && revoke;
	if (postControl([=]() -> Task<> {
		if (!weak) {
			auto &local = _session->local();
			if (chatByRawId(raw)
				|| local.hasStoredSecretChat(secretChatIdFromRawId(raw))) {
				done(false);
				co_return;
			}
			const auto &tombstones = local.secretChatTombstones();
			const auto i = tombstones.find(raw);
			const auto upgrade = revoke
				&& i != end(tombstones)
				&& !i->second;
			auto saved = true;
			if (upgrade) {
				saved = co_await discardWithTombstone(raw, true);
			}
			done(saved);
			co_return;
		}
		auto saved = false;
		if (justClear) {
			saved = co_await clearHistory(weak->peer(), revoke);
		} else {
			saved = co_await deleteChat(weak->peer(), revoke);
		}
		if (weak) {
			weak->hideHistory(false, removeBoth);
		}
		done(saved);
	})) {
		chat->hideHistory(true, removeBoth);
	} else {
		done(false);
	}
}

void Chat::hideHistory(bool hide, bool revoke) {
	if (revoke) {
		_pendingRevokes += hide ? 1 : -1;
	}
	Expects(hide || _pendingHistoryDeletions > 0);
	const auto previous = _pendingHistoryDeletions;
	_pendingHistoryDeletions += hide ? 1 : -1;
	if (previous && _pendingHistoryDeletions) {
		return;
	}
	invalidateViews();
	if (!hide) {
		refreshSentFiles();
	}
	auto &data = session().data();
	for (const auto &record : _history) {
		if (const auto item = data.message(_peer->id, MsgId(record.msgId))) {
			data.requestItemRepaint(item);
		}
	}
	if (const auto history = data.historyLoaded(_peer)) {
		history->updateChatListEntry();
		data.notifyHistoryChangeDelayed(history);
	}
}

void Instance::requestDeletion(
		not_null<SecretChatData*> peer,
		const std::vector<int64> &ids,
		Fn<void(bool)> done) {
	const auto chat = chatByRawId(peer->rawId());
	auto stored = std::vector<int64>();
	for (const auto id : ids) {
		const auto full = FullMsgId(peer->id, MsgId(id));
		if (!_failedFiles.contains(full)) {
			stored.push_back(id);
		} else if (const auto item = _session->data().message(full)) {
			_session->data().destroyMessageWithCacheCleanup(item);
		}
	}
	if (stored.empty() && !ids.empty()) {
		done(true);
	} else if (!chat || !chat->requestDeletion(stored, done)) {
		done(false);
	}
}

bool Chat::requestDeletion(
		const std::vector<int64> &ids,
		Fn<void(bool)> done) {
	const auto submit = [
		weak = base::make_weak(this),
		ids,
		done = std::move(done)
	]() -> Task<> {
		if (!weak) {
			done(false);
			co_return;
		}
		const auto result = co_await weak->deleteMessages(ids);
		weak->hide(ids, false);
		weak->refreshSentFiles();
		done(result.accepted());
	};
	const auto bytes = ids.size() * sizeof(int64);
	if (!_owner->enqueue(submit, bytes)
		&& !_owner->postControl(submit, bytes)) {
		return false;
	}
	auto &data = session().data();
	auto items = std::vector<not_null<HistoryItem*>>();
	for (const auto id : ids) {
		if (const auto item = data.message(_peer->id, MsgId(id))) {
			items.push_back(item);
		}
	}
	if (!items.empty()) {
		data.notifyItemsAboutToBeDestroyed(items);
	}
	hide(ids, true);
	return true;
}

void TrackDeletion(
		base::flat_map<int64, int> &deleting,
		int64 msgId,
		bool add) {
	if (add) {
		++deleting[msgId];
	} else if (const auto i = deleting.find(msgId)
			; i != deleting.end() && !--i->second) {
		deleting.erase(i);
	}
}

void Chat::hide(const std::vector<int64> &ids, bool add) {
	invalidateViews();
	for (const auto msgId : ids) {
		TrackDeletion(_deleting, msgId, add);
		if (const auto item = session().data().message(
			_peer->id,
			MsgId(msgId))) {
			session().data().requestItemRepaint(item);
		}
	}
}

bool Chat::hidden(int64 msgId) const {
	return deletionRequested(msgId) || blockedByDeletion(msgId);
}

bool Chat::deletionRequested(int64 msgId) const {
	return _pendingHistoryDeletions || _deleting.contains(msgId);
}

bool Chat::blockedByDeletion(int64 msgId) const {
	return _scrubbingIds.contains(msgId)
		|| session().local().secretChatRecordDenied(id(), msgId);
}

bool Chat::revoked(Storage::details::DeletionTarget target) const {
	if (hidden(target.msgId)) {
		return true;
	}
	const auto cached = cachedHead(target.msgId);
	return cached
		&& (cached->randomId != target.randomId
			|| ExpiredAt(cached->destroyAt, base::unixtime::now()));
}

Fn<bool()> Chat::viewGuard() const {
	return [weak = base::make_weak(this), revision = _viewRevision] {
		return weak
			&& !weak->_pendingHistoryDeletions
			&& weak->_viewRevision == revision
			&& !Core::App().passcodeLocked();
	};
}

void Chat::invalidateViews() {
	_lastSlice = {};
	++_viewRevision;
	invalidateSearchCache();
}

void Chat::updatePreviewDeadline(int64 msgId, TimeId deadline) {
	const auto i = _previewDeadlines.find(msgId);
	if (i != _previewDeadlines.end() && deadline > 0) {
		if (const auto live = i->second.lock()) {
			if (!*live || *live > deadline) {
				*live = deadline;
			}
		}
	}
}

} // namespace SecretChats
