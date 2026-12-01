/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "api/api_messages_search_merged.h"

#include "history/history.h"

namespace Api {

MessagesSearchMerged::MessagesSearchMerged(not_null<History*> history)
: _apiSearch(history) {
	if (const auto migrated = history->migrateFrom()) {
		_migratedSearch.emplace(migrated);
	}
	const auto checkWaitingForTotal = [=] {
		if (_waitingForTotal) {
			if (_concatedFound.total >= 0 && _migratedFirstFound.total >= 0) {
				_waitingForTotal = false;
				_concatedFound.total += _migratedFirstFound.total;
				_newFounds.fire({});
			}
		} else {
			_newFounds.fire({});
		}
	};

	const auto checkFull = [=](const FoundMessages &data) {
		if (data.total == int(_concatedFound.messages.size())) {
			_isFull = true;
			addFound(_migratedFirstFound);
		}
	};

	_apiSearch.messagesFounds(
	) | rpl::on_next([=](const FoundMessages &data) {
		const auto from = int(_concatedFound.messages.size());
		if (data.localHasMore) {
			if (data.localContinuation) {
				addFound(data);
				_concatedFound.total = data.total;
				_concatedFound.localHasMore = data.localHasMore;
				_nextFounds.fire_copy(from);
			} else {
				_concatedFound = data;
				_newFounds.fire({});
			}
		} else if (data.nextToken == _concatedFound.nextToken) {
			addFound(data);
			checkFull(data);
			_nextFounds.fire_copy(from);
		} else {
			_concatedFound = data;
			checkFull(data);
			checkWaitingForTotal();
		}
	}, _lifetime);

	if (_migratedSearch) {
		_migratedSearch->messagesFounds(
		) | rpl::on_next([=](const FoundMessages &data) {
			const auto from = int(_concatedFound.messages.size());
			if (_isFull) {
				addFound(data);
			}
			if (data.nextToken == _migratedFirstFound.nextToken) {
				_nextFounds.fire_copy(from);
			} else {
				_migratedFirstFound = data;
				checkWaitingForTotal();
			}
		}, _lifetime);
	}
}

void MessagesSearchMerged::disableMigrated() {
	_migratedSearch = std::nullopt;
	_waitingForTotal = false;
	_isFull = false;
}

void MessagesSearchMerged::addFound(const FoundMessages &data) {
	for (const auto &message : data.messages) {
		_concatedFound.messages.push_back(message);
	}
}

const FoundMessages &MessagesSearchMerged::messages() const {
	return _concatedFound;
}

bool MessagesSearchMerged::canLoadMore() const {
	return _concatedFound.localHasMore.value_or(
		int(_concatedFound.messages.size()) != _concatedFound.total);
}

const MessagesSearch::Request &MessagesSearchMerged::request() const {
	return _request;
}

void MessagesSearchMerged::clear() {
	_concatedFound = {};
	_migratedFirstFound = {};
	_waitingForTotal = false;
	_isFull = false;
}

void MessagesSearchMerged::search(const Request &search) {
	_request = search;
	_isFull = false;
	_waitingForTotal = (_migratedSearch != std::nullopt);
	if (_migratedSearch) {
		_migratedSearch->searchMessages(search);
	}
	_apiSearch.searchMessages(search);
}

void MessagesSearchMerged::searchMore() {
	if (_migratedSearch && _isFull) {
		_migratedSearch->searchMore();
	} else {
		_apiSearch.searchMore();
	}
}

std::optional<int> MessagesSearchMerged::removeFound(FullMsgId id) {
	const auto remove = [&](FoundMessages &found) -> std::optional<int> {
		auto &messages = found.messages;
		const auto i = ranges::find(messages, id);
		if (i == end(messages)) {
			return std::nullopt;
		}
		const auto index = int(i - begin(messages));
		messages.erase(i);
		--found.total;
		return index;
	};
	const auto index = remove(_concatedFound);
	const auto migratedIndex = remove(_migratedFirstFound);
	if (_waitingForTotal) {
		return std::nullopt;
	} else if (index || !migratedIndex) {
		return index;
	}
	--_concatedFound.total;
	return _concatedFound.total - _migratedFirstFound.total + *migratedIndex;
}

rpl::producer<> MessagesSearchMerged::newFounds() const {
	return _newFounds.events();
}

rpl::producer<int> MessagesSearchMerged::nextFounds() const {
	return _nextFounds.events();
}

} // namespace Api
