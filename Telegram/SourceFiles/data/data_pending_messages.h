/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

class History;
class HistoryItem;

namespace Data {

class Session;

struct PendingMessageRemoval {
	not_null<History*> history;
	base::flat_set<MsgId> ids;
	TimeId from = 0;
	TimeId till = 0;

	[[nodiscard]] bool full() const;
	[[nodiscard]] bool contains(MsgId id, TimeId date) const;
};

class PendingMessages final {
public:
	using Batch = std::shared_ptr<const std::vector<PendingMessageRemoval>>;

	[[nodiscard]] Batch add(std::vector<PendingMessageRemoval> removals);
	void remove(const Batch &batch);
	void unpin(
		not_null<HistoryItem*> item,
		const std::shared_ptr<MessageIdsList> &selection);
	[[nodiscard]] bool unpinning(
		FullMsgId id,
		const std::shared_ptr<MessageIdsList> &selection) const;
	void forgetUnpin(FullMsgId id);
	void restorePin(
		not_null<Session*> owner,
		FullMsgId id,
		const std::shared_ptr<MessageIdsList> &selection);
	[[nodiscard]] bool hidden(not_null<const HistoryItem*> item) const;
	[[nodiscard]] bool hidden(
		not_null<const History*> history,
		MsgId id,
		TimeId date) const;
	[[nodiscard]] rpl::producer<not_null<History*>> changes() const;

private:
	void refresh(const PendingMessageRemoval &removal);

	std::vector<Batch> _pending;
	base::flat_map<FullMsgId, std::weak_ptr<MessageIdsList>> _unpinned;
	rpl::event_stream<not_null<History*>> _changes;

};

} // namespace Data
