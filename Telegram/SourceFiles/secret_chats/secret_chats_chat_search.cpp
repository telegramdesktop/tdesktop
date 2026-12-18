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

Task<Chat::SearchResult> Chat::searchLocal(
		const QString &query,
		MsgId below,
		int limit,
		quint64 searchOwner) {
	const auto trimmed = query.trimmed();
	if (trimmed.isEmpty() || limit <= 0) {
		co_return {};
	}
	auto folded = Search::Fold(trimmed);
	const auto wipe = gsl::finally([&] { WipeAndClear(folded); });
	const auto valid = viewGuard();
	if (!valid()) {
		co_return {};
	}
	auto now = base::unixtime::now();
	if (!_searchQuery
		|| *_searchQuery != folded
		|| _searchOwner != searchOwner) {
		invalidateSearchCache();
		_searchOwner = searchOwner;
		_searchQuery = std::shared_ptr<QString>(
			std::make_unique<QString>(std::move(folded)).release(),
			[](QString *text) {
				WipeAndClear(*text);
				delete text;
			});
		_searchHidden.assign(
			_retainedUnreadableHidden.begin(),
			_retainedUnreadableHidden.end());
		for (const auto &[id, count] : _deleting) {
			_searchHidden.push_back(id);
		}
		for (const auto &record : _history) {
			if (!Searchable(record, now)
				&& !_retainedUnreadableHidden.contains(record.msgId)) {
				_searchHidden.push_back(record.msgId);
			}
		}
	}
	const auto current = _searchQuery;
	const auto hidden = _searchHidden;
	for (auto attempt = 0; attempt != 3; ++attempt) {
		const auto deadline = co_await session().local()
			.nextSecretChatDeadline(id(), now);
		if (!deadline || !valid() || current != _searchQuery) {
			co_return {};
		}
		auto result = co_await session().local().searchSecretChatMessages(
			searchOwner,
			id(),
			current,
			below.bare,
			limit,
			now,
			hidden);
		if (!valid() || current != _searchQuery || !result) {
			co_return {};
		}
		now = base::unixtime::now();
		if (!ExpiredAt(*deadline, now)) {
			co_return std::move(*result);
		}
	}
	co_return {};
}

void Chat::invalidateSearchCache() {
	_searchOwner = 0;
	_searchHidden = std::vector<int64>();
	_searchQuery.reset();
}

} // namespace SecretChats
