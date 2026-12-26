/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "data/data_paid_send.h"

#include "data/data_histories.h"
#include "data/data_peer.h"
#include "data/data_session.h"
#include "history/history_item.h"

namespace Data {

PaidSend::PaidSend(not_null<PeerData*> peer) : _peer(peer) {
}

PeerId PaidSend::peerId() const {
	return _peer->id;
}

bool PaidSend::empty() const {
	return _sends.empty();
}

bool PaidSend::groups(FullMsgId id) const {
	return (_sends.size() > 1 || _local.size() > 1)
		&& ranges::any_of(_local, [&](const auto &entry) {
			return entry.second == id;
		});
}

rpl::producer<> PaidSend::commits() const {
	return _commits.events();
}

void PaidSend::postpone(Fn<void()> send) {
	_sends.push_back(std::move(send));
}

void PaidSend::track(uint64 randomId, FullMsgId id) {
	if (IsClientMsgId(id.msg)) {
		_local.emplace_back(randomId, id);
	}
}

void PaidSend::onCancel(Fn<void()> callback) {
	_cancel.push_back(std::move(callback));
}

void PaidSend::commit() {
	_commits.fire({});
	auto &owner = _peer->owner();
	for (const auto &[randomId, id] : _local) {
		const auto item = owner.message(id);
		if (!item || !item->isSending()) {
			cancel();
			return;
		}
	}
	_local.clear();
	_cancel.clear();
	for (const auto &send : base::take(_sends)) {
		send();
	}
}

void PaidSend::cancel() {
	auto &owner = _peer->owner();
	_sends.clear();
	for (const auto &[randomId, id] : base::take(_local)) {
		owner.unregisterMessageRandomId(randomId);
		owner.unregisterMessageSentData(randomId);
		owner.histories().checkReplyTargetSent(id, 0);
		const auto item = owner.message(id);
		if (item && item->isSending()) {
			item->destroy();
		}
	}
	owner.sendHistoryChangeNotifications();
	for (const auto &callback : base::take(_cancel)) {
		callback();
	}
}

} // namespace Data
