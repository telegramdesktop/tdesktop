/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "storage/storage_sparse_ids_list.h"

class History;
class HistoryItem;
class SparseIdsSlice;
class SparseIdsMergedSlice;

namespace Data {

struct MessagesSlice;
struct MessagePosition;

struct HistoryReceivedSlice {
	const std::vector<MsgId> *messageIds = nullptr;
	std::optional<MsgRange> searchedRange;
};

struct HistoryHeldMessages {
	MsgId target = 0;
	MsgRange span;
	base::flat_set<MsgId> ids;
	base::flat_set<MsgId> excluded;
	bool reconcileAllowed = false;
};

class HistoryMessages final {
public:
	void addNew(MsgId messageId);
	void addExisting(
		MsgId messageId,
		MsgRange noSkipRange,
		bool incrementCount = false);
	void addSlice(
		std::vector<MsgId> &&messageIds,
		MsgRange noSkipRange,
		std::optional<int> count);
	void addReceivedSlice(
		std::vector<MsgId> &&messageIds,
		MsgRange noSkipRange,
		std::optional<int> count,
		std::optional<MsgRange> searchedRange);
	void removeOne(MsgId messageId);
	void removeAll();
	void invalidateBottom();

	[[nodiscard]] Storage::SparseIdsListResult snapshot(
		const Storage::SparseIdsListQuery &query) const;
	[[nodiscard]] std::optional<int> countAfter(
		MsgId tillId,
		int limit,
		Fn<bool(MsgId)> counts) const;
	[[nodiscard]] bool anyOf(Fn<bool(MsgId)> check) const;
	[[nodiscard]] auto sliceUpdated() const
		-> rpl::producer<Storage::SparseIdsSliceUpdate>;
	[[nodiscard]] rpl::producer<MsgId> oneRemoved() const;
	[[nodiscard]] rpl::producer<> allRemoved() const;
	[[nodiscard]] rpl::producer<> bottomInvalidated() const;
	[[nodiscard]] rpl::producer<HistoryReceivedSlice> sliceReceived() const;

private:
	Storage::SparseIdsList _chat;
	rpl::event_stream<MsgId> _oneRemoved;
	rpl::event_stream<> _allRemoved;
	rpl::event_stream<> _bottomInvalidated;
	rpl::event_stream<HistoryReceivedSlice> _sliceReceived;

};

[[nodiscard]] rpl::producer<SparseIdsSlice> HistoryViewer(
	not_null<History*> history,
	MsgId aroundId,
	int limitBefore,
	int limitAfter,
	std::shared_ptr<HistoryHeldMessages> held = nullptr);

[[nodiscard]] rpl::producer<SparseIdsMergedSlice> HistoryMergedViewer(
	not_null<History*> history,
	/*Universal*/MsgId universalAroundId,
	int limitBefore,
	int limitAfter,
	std::shared_ptr<HistoryHeldMessages> held = nullptr);

[[nodiscard]] std::shared_ptr<HistoryHeldMessages> HoldHistoryMessages(
	not_null<HistoryItem*> item);

[[nodiscard]] rpl::producer<MessagesSlice> HistoryMessagesViewer(
	not_null<History*> history,
	MessagePosition aroundId,
	int limitBefore,
	int limitAfter,
	std::shared_ptr<HistoryHeldMessages> held = nullptr);

} // namespace Data
