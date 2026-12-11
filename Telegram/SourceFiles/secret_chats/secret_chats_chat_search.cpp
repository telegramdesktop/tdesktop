/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "secret_chats/secret_chats_chat_search.h"

#include "base/unixtime.h"
#include "main/main_session.h"
#include "secret_chats/secret_chats_chat.h"
#include "secret_chats/secret_chats_instance.h"
#include "secret_chats/secret_chats_lifetime.h"
#include "secret_chats/secret_chats_search_text.h"
#include "storage/storage_account.h"

namespace SecretChats {
[[nodiscard]] bool Searchable(const HistoryRecord &record, TimeId now) {
	return !record.ttlChange
		&& !record.screenshot
		&& !record.payloadUnreadable
		&& !ExpiredAt(record.destroyAt, now);
}

Chat::SearchResult Chat::searchLocal(
		const QString &query,
		MsgId below,
		int limit,
		const void *searchOwner) {
	const auto trimmed = query.trimmed();
	if (trimmed.isEmpty() || limit <= 0) {
		return {};
	}
	auto folded = Search::Fold(trimmed);
	const auto wipe = gsl::finally([&] { WipeAndClear(folded); });
	const auto now = base::unixtime::now();
	if (!_searchQuery
		|| *_searchQuery != folded
		|| _searchOwner != searchOwner) {
		invalidateSearchCache();
		_searchOwner = searchOwner;
		_searchQuery = std::make_shared<QString>(std::move(folded));
		_searchHidden.assign(
			_retainedUnreadableHidden.begin(),
			_retainedUnreadableHidden.end());
		for (const auto &record : _history) {
			if (!Searchable(record, now)
				&& !_retainedUnreadableHidden.contains(record.msgId)) {
				_searchHidden.push_back(record.msgId);
			}
		}
	}
	return session().local().searchSecretChatMessages(
		searchOwner,
		id(),
		_searchQuery,
		below.bare,
		limit,
		now,
		std::span<const int64>(_searchHidden)
	).value_or(SearchResult());
}

void Chat::invalidateSearchCache() {
	_searchOwner = nullptr;
	_searchHidden = std::vector<int64>();
	if (_searchQuery) {
		WipeAndClear(*_searchQuery);
		_searchQuery.reset();
	}
}

} // namespace SecretChats
