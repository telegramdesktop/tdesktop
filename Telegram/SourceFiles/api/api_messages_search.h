/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/qt/qt_compare.h"
#include "base/binary_guard.h"
#include "base/weak_ptr.h"
#include "data/data_message_reaction_id.h"

class HistoryItem;
class History;
class PeerData;

namespace Data {
struct ReactionId;
} // namespace Data

namespace SecretChats {
class ViewRequest;
} // namespace SecretChats

namespace Api {

enum class SearchFilter {
	NoFilter,
	Pinned,
};

struct FoundMessages {
	int total = -1;
	MessageIdsList messages;
	QString nextToken;
	std::optional<bool> localHasMore = std::nullopt;
	bool localContinuation = false;
};

class MessagesSearch final : public base::has_weak_ptr {
public:
	struct Request {
		QString query;
		PeerData *from = nullptr;
		std::vector<Data::ReactionId> tags;
		MsgId topMsgId;
		SearchFilter filter = SearchFilter::NoFilter;
		PeerData *savedPeer = nullptr;

		friend inline bool operator==(
			const Request &,
			const Request &) = default;
		friend inline auto operator<=>(
			const Request &,
			const Request &) = default;
	};

	explicit MessagesSearch(not_null<History*> history);
	~MessagesSearch();

	void searchMessages(Request request);
	void searchMore();

	[[nodiscard]] rpl::producer<FoundMessages> messagesFounds() const;

private:
	using TLMessages = MTPmessages_Messages;
	void searchRequest();
	void searchLocal();
	void searchReceived(
		const TLMessages &result,
		mtpRequestId requestId,
		const QString &nextToken);

	const not_null<History*> _history;

	base::flat_map<QString, TLMessages> _cacheOfStartByToken;

	Request _request;
	MsgId _offsetId;
	bool _localSearchFinished = false;
	quint64 _localSearchOwner = 0;
	base::binary_guard _localSearch;
	std::unique_ptr<SecretChats::ViewRequest> _localView;

	int _searchInHistoryRequest = 0; // Not real mtpRequestId.
	mtpRequestId _requestId = 0;
	bool _cacheOutdated = false;

	rpl::event_stream<FoundMessages> _messagesFounds;

	rpl::lifetime _lifetime;

};

} // namespace Api
