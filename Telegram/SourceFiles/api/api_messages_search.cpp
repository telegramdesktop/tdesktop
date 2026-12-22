/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "api/api_messages_search.h"

#include "apiwrap.h"
#include "base/random.h"
#include "data/data_channel.h"
#include "data/data_histories.h"
#include "data/data_message_reaction_id.h"
#include "data/data_peer.h"
#include "data/data_secret_chat.h"
#include "data/data_session.h"
#include "history/view/history_view_element.h"
#include "history/history.h"
#include "history/history_item.h"
#include "main/main_session.h"
#include "secret_chats/secret_chats_chat.h"
#include "secret_chats/secret_chats_instance.h"
#include "secret_chats/secret_chats_view_request.h"
#include "storage/storage_account.h"

namespace Api {
namespace {

constexpr auto kSearchPerPage = 50;

[[nodiscard]] MessageIdsList HistoryItemsFromTL(
		not_null<Data::Session*> data,
		const QVector<MTPMessage> &messages) {
	auto result = MessageIdsList();
	for (const auto &message : messages) {
		const auto peerId = PeerFromMessage(message);
		if (data->peerLoaded(peerId)) {
			if (DateFromMessage(message)) {
				const auto item = data->addNewMessage(
					message,
					MessageFlags(),
					NewMessageType::Existing);
				result.push_back(item->fullId());
			}
		} else {
			LOG(("API Error: a search results with not loaded peer %1"
				).arg(peerId.value));
		}
	}
	return result;
}

[[nodiscard]] QString RequestToToken(
		const MessagesSearch::Request &request) {
	auto result = request.query;
	if (request.from) {
		result += '\n' + QString::number(request.from->id.value);
	}
	if (request.savedPeer) {
		result += u"\nsaved"_q + QString::number(request.savedPeer->id.value);
	}
	for (const auto &tag : request.tags) {
		result += '\n';
		if (const auto customId = tag.custom()) {
			result += u"custom"_q + QString::number(customId);
		} else {
			result += u"emoji"_q + tag.emoji();
		}
	}
	switch (request.filter) {
	case SearchFilter::NoFilter: break;
	case SearchFilter::Pinned: result += u"\npinned"_q; break;
	}
	return result;
}

[[nodiscard]] MTPMessagesFilter PrepareFilter(SearchFilter filter) {
	switch (filter) {
	case SearchFilter::Pinned:
		return MTP_inputMessagesFilterPinned();
	case SearchFilter::NoFilter:
		return MTP_inputMessagesFilterEmpty();
	}
	return MTP_inputMessagesFilterEmpty();
}

} // namespace

MessagesSearch::MessagesSearch(not_null<History*> history)
: _history(history) {
	_history->owner().itemRemoved(
	) | rpl::filter([=](not_null<const HistoryItem*> item) {
		return item->isRegular() && (item->history() == _history);
	}) | rpl::on_next([=] {
		_cacheOutdated = true;
	}, _lifetime);
}

MessagesSearch::~MessagesSearch() {
	if (_history->peer->isSecretChat()) {
		_history->session().local().releaseSecretChatSearch(
			_localSearchOwner);
		if (const auto secret = _history->peer->asSecretChat()) {
			if (const auto chat
				= _history->session().secretChats().chatByRawId(
					secret->rawId())) {
				chat->wipeSearchCache(_localSearchOwner);
			}
		}
	}
	_history->owner().histories().cancelRequest(
		base::take(_searchInHistoryRequest));
}

void MessagesSearch::searchMessages(Request request) {
	_history->owner().histories().cancelRequest(
		base::take(_searchInHistoryRequest));
	if (base::take(_cacheOutdated)) {
		_cacheOfStartByToken.clear();
	}
	_localSearch = nullptr;
	if (_localView) {
		_localView->cancel();
	}
	_request = std::move(request);
	_offsetId = {};
	_localSearchFinished = false;
	searchRequest();
}

void MessagesSearch::searchMore() {
	if (!_offsetId
		|| _searchInHistoryRequest
		|| _requestId
		|| _localSearchFinished
		|| _localSearch) {
		return;
	}
	searchRequest();
}

void MessagesSearch::searchRequest() {
	if (_history->peer->isSecretChat()) {
		searchLocal();
		return;
	}
	const auto nextToken = RequestToToken(_request);
	if (!_offsetId) {
		const auto it = _cacheOfStartByToken.find(nextToken);
		if (it != end(_cacheOfStartByToken)) {
			_requestId = 0;
			searchReceived(it->second, _requestId, nextToken);
			return;
		}
	}
	auto callback = [=](Fn<void()> finish) {
		using Flag = MTPmessages_Search::Flag;
		const auto from = _request.from;
		const auto fromPeer = _history->peer->isUser() ? nullptr : from;
		const auto savedPeer = _history->peer->isSelf()
			? from
			: _request.savedPeer;
		_requestId = _history->session().api().request(MTPmessages_Search(
			MTP_flags((fromPeer ? Flag::f_from_id : Flag())
				| (savedPeer ? Flag::f_saved_peer_id : Flag())
				| (_request.topMsgId ? Flag::f_top_msg_id : Flag())
				| (_request.tags.empty() ? Flag() : Flag::f_saved_reaction)),
			_history->peer->input(),
			MTP_string(_request.query),
			(fromPeer ? fromPeer->input() : MTP_inputPeerEmpty()),
			(savedPeer ? savedPeer->input() : MTP_inputPeerEmpty()),
			MTP_vector_from_range(_request.tags | ranges::views::transform(
				Data::ReactionToMTP
			)),
			MTP_int(_request.topMsgId), // top_msg_id
			PrepareFilter(_request.filter),
			MTP_int(0), // min_date
			MTP_int(0), // max_date
			MTP_int(_offsetId), // offset_id
			MTP_int(0), // add_offset
			MTP_int(kSearchPerPage),
			MTP_int(0), // max_id
			MTP_int(0), // min_id
			MTP_long(0) // hash
		)).done([=](const TLMessages &result, mtpRequestId id) {
			_searchInHistoryRequest = 0;
			searchReceived(result, id, nextToken);
			finish();
		}).fail([=](const MTP::Error &error, mtpRequestId id) {
			_searchInHistoryRequest = 0;

			if (_requestId == id) {
				_requestId = 0;
			}
			if (error.type() == u"SEARCH_QUERY_EMPTY"_q) {
				_messagesFounds.fire({ 0, MessageIdsList(), nextToken });
			}

			finish();
		}).send();
		return _requestId;
	};
	_searchInHistoryRequest = _history->owner().histories().sendRequest(
		_history,
		Data::Histories::RequestType::History,
		std::move(callback));
}

void MessagesSearch::searchLocal() {
	const auto query = _request.query.trimmed();
	const auto secret = _history->peer->asSecretChat();
	auto &chats = _history->session().secretChats();
	if (!_localSearchOwner) {
		_localSearchOwner = base::RandomValue<quint64>();
	}
	const auto apply = [=](SecretChats::Chat::SearchResult result) {
		auto found = FoundMessages{ result.total, {}, RequestToToken(
			_request) };
		found.localContinuation = bool(_offsetId);
		found.messages.reserve(result.ids.size());
		for (const auto msgId : result.ids) {
			found.messages.push_back({ _history->peer->id, MsgId(msgId) });
		}
		if (!found.messages.empty()) {
			_offsetId = found.messages.back().msg;
		}
		_localSearchFinished = found.messages.size() < kSearchPerPage;
		found.localHasMore = !_localSearchFinished;
		_localSearch = nullptr;
		_messagesFounds.fire(std::move(found));
	};
	const auto chat = secret ? chats.chatByRawId(secret->rawId()) : nullptr;
	if (!chat || query.isEmpty()) {
		if (chat) {
			chat->wipeSearchCache(_localSearchOwner);
		}
		_history->session().local().releaseSecretChatSearch(
			_localSearchOwner);
		apply({});
		return;
	}
	auto request = [
		guard = _localSearch.make_guard(),
		weak = base::make_weak(chat),
		visible = chat->viewGuard(),
		owner = _localSearchOwner,
		offset = _offsetId,
		query,
		apply
	]() -> SecretChats::Task<> {
		if (!guard) {
			co_return;
		}
		auto result = SecretChats::Chat::SearchResult();
		if (weak && visible()) {
			result = co_await weak->searchLocal(
				query,
				offset,
				kSearchPerPage,
				owner);
		}
		if (guard) {
			apply(visible()
				? std::move(result)
				: SecretChats::Chat::SearchResult());
		}
	};
	const auto bytes = query.size() * sizeof(QChar);
	if (bytes > Storage::SecretChatQueue::kMaxBytes) {
		apply({});
		return;
	}
	if (!_localView) {
		_localView = std::make_unique<SecretChats::ViewRequest>();
	}
	_localView->submit(&_history->session(), std::move(request), bytes);
}

void MessagesSearch::searchReceived(
		const TLMessages &result,
		mtpRequestId requestId,
		const QString &nextToken) {
	if (requestId != _requestId) {
		return;
	}
	const auto weak = base::make_weak(this);
	const auto peer = _history->peer;
	auto &owner = _history->owner();
	auto found = result.match([&](const MTPDmessages_messages &data) {
		if (_requestId != 0) {
			// Don't apply cached data!
			owner.processUsers(data.vusers());
			owner.processChats(data.vchats());
			peer->processTopics(data.vtopics());
		}
		auto items = HistoryItemsFromTL(&owner, data.vmessages().v);
		const auto total = int(data.vmessages().v.size());
		return FoundMessages{ total, std::move(items), nextToken };
	}, [&](const MTPDmessages_messagesSlice &data) {
		if (_requestId != 0) {
			// Don't apply cached data!
			owner.processUsers(data.vusers());
			owner.processChats(data.vchats());
			peer->processTopics(data.vtopics());
		}
		auto items = HistoryItemsFromTL(&owner, data.vmessages().v);
		// data.vnext_rate() is used only in global search.
		const auto total = int(data.vcount().v);
		return FoundMessages{ total, std::move(items), nextToken };
	}, [&](const MTPDmessages_channelMessages &data) {
		if (_requestId != 0) {
			// Don't apply cached data!
			owner.processUsers(data.vusers());
			owner.processChats(data.vchats());
			if (const auto channel = peer->asChannel()) {
				channel->ptsReceived(data.vpts().v);
			} else {
				LOG(("API Error: "
					"received messages.channelMessages when no channel "
					"was passed!"));
			}
			peer->processTopics(data.vtopics());
		}
		auto items = HistoryItemsFromTL(&owner, data.vmessages().v);
		const auto total = int(data.vcount().v);
		return FoundMessages{ total, std::move(items), nextToken };
	}, [](const MTPDmessages_messagesNotModified &data) {
		return FoundMessages{};
	});
	if (!weak) {
		return;
	}
	if (!_offsetId) {
		_cacheOfStartByToken.emplace(nextToken, result);
	}
	_requestId = 0;
	_offsetId = found.messages.empty()
		? MsgId()
		: found.messages.back().msg;
	_messagesFounds.fire(std::move(found));
}

rpl::producer<FoundMessages> MessagesSearch::messagesFounds() const {
	return _messagesFounds.events();
}

} // namespace Api
