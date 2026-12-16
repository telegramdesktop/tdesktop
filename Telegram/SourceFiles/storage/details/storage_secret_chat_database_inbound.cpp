#include "storage/details/storage_secret_chat_database_inbound.h"

#include "storage/details/storage_secret_chat_database.h"
#include "storage/details/storage_secret_chat_database_sql.h"

#include <QtCore/QtEndian>

namespace Storage::details {
constexpr auto kMaxDeferredInboundPerChat = 1024;

bool CreateInboundQueue(tdesktop_sqlite3 *handle) {
	return sql::Execute(
		handle,
		"CREATE TABLE deferred_inbound("
		"chat INTEGER NOT NULL,id INTEGER NOT "
		"NULL CHECK(typeof(id)='integer' AND id>0),"
		"random_id INTEGER NOT NULL,value BLOB NOT NULL,"
		"PRIMARY KEY(chat,id),UNIQUE(chat,random_id)) WITHOUT ROWID");
}

bool SecretChatDatabase::enqueueDeferredInbound(
		quint64 chat,
		quint64 randomId,
		const QByteArray &value) {
	return !value.isEmpty()
		&& transaction([&] {
		const auto bindIdentity = [&](const sql::Statement &statement) {
			return statement
				&& tdesktop_sqlite3_bind_int64(
				statement.get(),
				1,
				chat) == SQLITE_OK
				&& tdesktop_sqlite3_bind_int64(
					statement.get(),
					2,
					randomId) == SQLITE_OK;
		};
		auto existing = sql::Prepare(
			_handle,
			"SELECT 1 FROM deferred_inbound "
			"WHERE chat=?1 AND random_id=?2");
		if (!bindIdentity(existing)) {
			return false;
		}
		const auto found = tdesktop_sqlite3_step(existing.get());
		if (found == SQLITE_ROW) {
			return true;
		} else if (found != SQLITE_DONE) {
			return false;
		}
		auto count = sql::Prepare(
			_handle,
			"SELECT count(*) FROM deferred_inbound WHERE chat=?1");
		if (!count
			|| tdesktop_sqlite3_bind_int64(
				count.get(),
				1,
				chat) != SQLITE_OK) {
			return false;
		}
		if (tdesktop_sqlite3_step(count.get()) != SQLITE_ROW) {
			return false;
		}
		if (tdesktop_sqlite3_column_int64(count.get(), 0)
			>= kMaxDeferredInboundPerChat) {
			count.reset();
			auto trim = sql::Prepare(
				_handle,
				"DELETE FROM deferred_inbound WHERE chat=?1 AND id IN ("
				"SELECT id FROM deferred_inbound WHERE chat=?1 "
				"ORDER BY id DESC LIMIT -1 OFFSET ?2)");
			if (!trim
				|| tdesktop_sqlite3_bind_int64(
					trim.get(),
					1,
					chat) != SQLITE_OK
				|| tdesktop_sqlite3_bind_int(
					trim.get(),
					2,
					kMaxDeferredInboundPerChat - 1) != SQLITE_OK
				|| tdesktop_sqlite3_step(trim.get()) != SQLITE_DONE) {
				return false;
			}
		}
		auto insert = sql::Prepare(
			_handle,
			"INSERT INTO deferred_inbound(chat,id,random_id,value) "
			"SELECT ?1,coalesce(max(id),0)+1,?2,?3 "
			"FROM deferred_inbound WHERE chat=?1");
		return bindIdentity(insert)
			&& tdesktop_sqlite3_bind_blob64(
				insert.get(),
				3,
				value.constData(),
				value.size(),
				SQLITE_STATIC) == SQLITE_OK
			&& tdesktop_sqlite3_step(insert.get()) == SQLITE_DONE;
	});
}

auto SecretChatDatabase::deferredInbound(
		quint64 chat,
		int limit,
		qint64 afterId) const
-> std::optional<std::vector<Record>> {
	const auto boundedLimit = (limit >= 0
		&& !(limit > kMaxDeferredInboundPerChat))
		? limit
		: kMaxDeferredInboundPerChat;
	auto rows = sql::Prepare(
		_handle,
		"SELECT id,value FROM deferred_inbound "
		"WHERE chat=? AND id>? ORDER BY id LIMIT ?");
	if (!rows
		|| tdesktop_sqlite3_bind_int64(rows.get(), 1, chat) != SQLITE_OK
		|| tdesktop_sqlite3_bind_int64(rows.get(), 2, afterId) != SQLITE_OK
		|| tdesktop_sqlite3_bind_int(
			rows.get(),
			3,
			boundedLimit) != SQLITE_OK) {
		return std::nullopt;
	}
	auto result = std::vector<Record>();
	while (true) {
		const auto step = tdesktop_sqlite3_step(rows.get());
		if (step == SQLITE_DONE) {
			return result;
		} else if (step != SQLITE_ROW) {
			return std::nullopt;
		}
		result.push_back({
			tdesktop_sqlite3_column_int64(rows.get(), 0),
			sql::Blob(rows, 1),
		});
	}
}

bool SecretChatDatabase::removeDeferredInbound(
		quint64 chat,
		qint64 row,
		quint64 randomId) {
	auto remove = sql::Prepare(
		_handle,
		"DELETE FROM deferred_inbound WHERE chat=? AND id=? AND random_id=?");
	return remove
		&& tdesktop_sqlite3_bind_int64(remove.get(), 1, chat) == SQLITE_OK
		&& tdesktop_sqlite3_bind_int64(remove.get(), 2, row) == SQLITE_OK
		&& tdesktop_sqlite3_bind_int64(remove.get(), 3, randomId) == SQLITE_OK
		&& write(remove.get());
}

bool SecretChatDatabase::clearDeferredInbound(quint64 chat) {
	auto clear = sql::Prepare(
		_handle,
		"DELETE FROM deferred_inbound WHERE chat=?");
	return clear
		&& tdesktop_sqlite3_bind_int64(clear.get(), 1, chat) == SQLITE_OK
		&& write(clear.get());
}

} // namespace Storage::details
