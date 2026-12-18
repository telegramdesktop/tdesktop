#include "storage/details/storage_secret_chat_database_heads.h"

#include "secret_chats/secret_chats_store.h"
#include "storage/details/storage_secret_chat_database.h"
#include "storage/details/storage_secret_chat_database_sql.h"

namespace Storage::details {
namespace {

using Filter = SecretChatDatabase::HeadFilter;
using HeadQuery = SecretChatDatabase::HeadQuery;
using sql::Statement;

constexpr auto kHeadPageLimit = 1024;

constexpr auto kHeadIndexes = "CREATE INDEX history_head_ids "
	"ON records(chat,id) WHERE kind=3;"
	"CREATE INDEX history_head_random "
	"ON records(chat,secret_chat_head(value,0),id) WHERE kind=3;"
	"CREATE INDEX history_head_inbox ON records(chat,id) "
	"WHERE kind=3 AND secret_chat_head(value,1)=1;"
	"CREATE INDEX history_head_dates "
	"ON records(chat,secret_chat_head(value,2),"
	"secret_chat_head(value,3),id) WHERE kind=3;"
	"CREATE INDEX history_head_ttl "
	"ON records(chat,secret_chat_head(value,4),id) WHERE kind=3;"
	"CREATE INDEX history_head_uploads ON records(chat,id) "
	"WHERE kind=3 AND secret_chat_head(value,5)=1;"
	"CREATE INDEX history_head_read ON records(chat,id) "
	"WHERE kind=3 AND secret_chat_head(value,6)=1;";

void HeadField(
		tdesktop_sqlite3_context *context,
		int,
		tdesktop_sqlite3_value **arguments) {
	const auto value = arguments[0];
	const auto head = SecretChats::DeserializeHead(
		QByteArray::fromRawData(
			static_cast<const char*>(tdesktop_sqlite3_value_blob(value)),
			tdesktop_sqlite3_value_bytes(value)));
	if (!head) {
		tdesktop_sqlite3_result_null(context);
		return;
	}
	const auto inbox = !head->out && !head->ttlChange && !head->screenshot;
	const auto unstarted = !head->destroyAt && head->ttl > 0;
	auto result = qint64(0);
	switch (tdesktop_sqlite3_value_int(arguments[1])) {
	case 0: result = qint64(head->randomId); break;
	case 1: result = inbox; break;
	case 2: result = head->out; break;
	case 3: result = head->date; break;
	case 4:
		result = !unstarted ? 0
			: (head->out && !head->ttlChange) ? 2
			: inbox ? 1 : 0;
		break;
	case 5: result = head->out && !head->ttlChange && head->fileMissing;
		break;
	case 6: result = inbox && !head->unread; break;
	}
	tdesktop_sqlite3_result_int64(context, result);
}

[[nodiscard]] const char *IndexFor(Filter filter) {
	switch (filter) {
	case Filter::All: return "history_head_ids";
	case Filter::RandomId: return "history_head_random";
	case Filter::Inbox: return "history_head_inbox";
	case Filter::Inbound:
	case Filter::Outbound: return "history_head_dates";
	case Filter::InboxTtl:
	case Filter::OutboxTtl: return "history_head_ttl";
	case Filter::UnfinishedUpload: return "history_head_uploads";
	case Filter::StoredRead: return "history_head_read";
	}
	return "history_head_ids";
}

[[nodiscard]] Statement Query(
		tdesktop_sqlite3 *handle,
		quint64 chat,
		const HeadQuery &query,
		bool count) {
	auto sql = QByteArray(count ? "SELECT count(*)" : "SELECT id,value");
	const auto filter = query.filter;
	const auto randomCount = (filter == Filter::RandomId)
		? query.randomIds.size()
		: size_t(0);
	if (randomCount > kHeadPageLimit
		|| query.messageIds.size() > kHeadPageLimit) {
		return Statement(nullptr, &tdesktop_sqlite3_finalize);
	}
	const auto firstMessage = 7 + int(randomCount);
	sql += " FROM records INDEXED BY ";
	sql += IndexFor(filter);
	sql += " WHERE chat=?1 AND kind=3 AND id BETWEEN ?2 AND ?3";
	auto dateOrder = false;
	switch (filter) {
	case Filter::All: break;
	case Filter::Inbox: sql += " AND secret_chat_head(value,1)=1"; break;
	case Filter::Inbound:
	case Filter::Outbound:
		sql += (filter == Filter::Outbound)
			? " AND secret_chat_head(value,2)=1"
			: " AND secret_chat_head(value,2)=0";
		dateOrder = query.newestFirst && query.orderByDate;
		break;
	case Filter::InboxTtl: sql += " AND secret_chat_head(value,4)=1"; break;
	case Filter::OutboxTtl: sql += " AND secret_chat_head(value,4)=2"; break;
	case Filter::UnfinishedUpload:
		sql += " AND secret_chat_head(value,5)=1";
		break;
	case Filter::StoredRead: sql += " AND secret_chat_head(value,6)=1"; break;
	case Filter::RandomId:
		if (query.randomIds.empty()) {
			sql += " AND secret_chat_head(value,0)=?5";
		} else {
			sql += " AND secret_chat_head(value,0) IN (";
			auto index = 7;
			for (auto i = size_t(0); i < query.randomIds.size(); ++i) {
				sql += i ? ",?" : "?";
				sql += QByteArray::number(index++);
			}
			sql += ')';
		}
		break;
	}
	if (!query.messageIds.empty()) {
		sql += " AND id IN (";
		for (auto i = 0; i != int(query.messageIds.size()); ++i) {
			sql += i ? ",?" : "?";
			sql += QByteArray::number(firstMessage + i);
		}
		sql += ')';
	}
	if (query.maxDate != std::numeric_limits<qint32>::max()) {
		sql += " AND secret_chat_head(value,3)<=?4";
	}
	if (!count) {
		sql += dateOrder ? " ORDER BY secret_chat_head(value,3) DESC,id DESC"
			: query.newestFirst ? " ORDER BY id DESC" : " ORDER BY id";
		sql += " LIMIT ?6";
	}
	auto raw = (tdesktop_sqlite3_stmt*)nullptr;
	tdesktop_sqlite3_prepare_v2(handle, sql.constData(), -1, &raw, nullptr);
	auto result = Statement(raw, &tdesktop_sqlite3_finalize);
	const auto bind = [&](int index, qint64 value) {
		return tdesktop_sqlite3_bind_int64(raw, index, value) == SQLITE_OK;
	};
	if (!result
		|| !bind(1, qint64(chat))
		|| !bind(2, query.first)
		|| !bind(3, query.last)
		|| ((query.maxDate != std::numeric_limits<qint32>::max())
			&& !bind(4, query.maxDate))
		|| (filter == Filter::RandomId
			&& query.randomIds.empty()
			&& !bind(5, qint64(query.randomId)))
		|| (!count
			&& !bind(
				6,
				query.limit < 0 || query.limit > kHeadPageLimit
					? kHeadPageLimit
					: query.limit))) {
		result.reset();
	}
	if (result) {
		auto index = firstMessage;
		for (const auto id : query.messageIds) {
			if (!bind(index++, id)) {
				result.reset();
				break;
			}
		}
	}
	if (result && filter == Filter::RandomId) {
		auto index = 7;
		for (const auto randomId : query.randomIds) {
			if (!bind(index++, qint64(randomId))) {
				result.reset();
				break;
			}
		}
	}
	return result;
}

} // namespace

bool RegisterHeadFunction(tdesktop_sqlite3 *handle) {
	return tdesktop_sqlite3_create_function_v2(
		handle,
		"secret_chat_head",
		2,
		SQLITE_UTF8 | SQLITE_DETERMINISTIC | SQLITE_INNOCUOUS,
		nullptr,
		&HeadField,
		nullptr,
		nullptr,
		nullptr) == SQLITE_OK;
}

bool CreateHeadIndexes(tdesktop_sqlite3 *handle) {
	return tdesktop_sqlite3_exec(
		handle,
		kHeadIndexes,
		nullptr,
		nullptr,
		nullptr) == SQLITE_OK;
}

auto SecretChatDatabase::historyHeads(
		quint64 chat, const HeadQuery &query) const
-> std::optional<std::vector<Record>> {
	const auto stmt = Query(_handle, chat, query, false);
	if (!stmt) {
		return std::nullopt;
	}
	auto result = std::vector<Record>();
	if (query.limit > 0) {
		result.reserve(query.limit > kHeadPageLimit
			? kHeadPageLimit
			: query.limit);
	}
	auto step = tdesktop_sqlite3_step(stmt.get());
	for (; step == SQLITE_ROW; step = tdesktop_sqlite3_step(stmt.get())) {
		++_headRowsRead;
		result.push_back({
			tdesktop_sqlite3_column_int64(stmt.get(), 0),
			sql::Blob(stmt, 1),
		});
	}
	return (step == SQLITE_DONE) ? std::make_optional(std::move(result))
		: std::nullopt;
}

auto SecretChatDatabase::historyHeadCount(
		quint64 chat,
		const HeadQuery &query) const -> std::optional<int> {
	const auto stmt = Query(_handle, chat, query, true);
	if (!stmt || tdesktop_sqlite3_step(stmt.get()) != SQLITE_ROW) {
		return std::nullopt;
	}
	return tdesktop_sqlite3_column_int(stmt.get(), 0);
}

} // namespace Storage::details
