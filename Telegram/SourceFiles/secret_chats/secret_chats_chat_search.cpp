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
namespace {

[[nodiscard]] const HistoryRecord *FindRecord(
		const std::vector<HistoryRecord> &records,
		int64 msgId) {
	const auto i = ranges::lower_bound(
		records,
		msgId,
		ranges::less(),
		&HistoryRecord::msgId);
	return (i != end(records) && i->msgId == msgId)
		? &*i
		: nullptr;
}

} // namespace

[[nodiscard]] bool Searchable(const HistoryRecord &record, TimeId now) {
	return !record.ttlChange
		&& !record.screenshot
		&& !record.payloadUnreadable
		&& !ExpiredAt(record.destroyAt, now);
}

Chat::SearchResult Chat::searchLocal(
		const QString &query,
		MsgId below,
		int limit) {
	auto result = SearchResult();
	const auto trimmed = query.trimmed();
	if (trimmed.isEmpty() || limit <= 0) {
		return result;
	}
	auto folded = Search::Fold(trimmed);
	const auto wipe = gsl::finally([&] { WipeAndClear(folded); });
	if (!_searchCache.valid || _searchCache.folded != folded) {
		auto matches = session().local().searchSecretChatMessages(
			id(),
			folded);
		if (!matches) {
			return result;
		}
		invalidateSearchCache();
		_searchCache.folded = std::move(folded);
		_searchCache.matches = std::move(*matches);
		_searchCache.valid = true;
	}
	const auto now = base::unixtime::now();
	auto total = 0;
	for (const auto msgId : _searchCache.matches) {
		const auto record = FindRecord(_history, msgId);
		if (!record || !Searchable(*record, now)) {
			continue;
		}
		++total;
		if (below && (MsgId(msgId) >= below)) {
			continue;
		}
		if (int(result.ids.size()) < limit) {
			result.ids.push_back(msgId);
		}
	}
	result.total = total;
	return result;
}

void Chat::invalidateSearchCache() {
	_searchCache.valid = false;
	WipeAndClear(_searchCache.folded);
	_searchCache.matches.clear();
}

} // namespace SecretChats
