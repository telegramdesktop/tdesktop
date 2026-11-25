#include "storage/details/storage_secret_chat_database_inbound.h"

#include "storage/details/storage_secret_chat_database.h"
#include "storage/details/storage_secret_chat_database_sql.h"

#include <QtCore/QtEndian>

namespace Storage::details {

bool CreateInboundQueue(tdesktop_sqlite3 *handle) {
	return sql::Execute(
		handle,
		"CREATE TABLE deferred_inbound("
		"chat INTEGER NOT NULL,id INTEGER NOT "
		"NULL CHECK(typeof(id)='integer' AND id>0),"
		"random_id INTEGER NOT NULL,value BLOB NOT NULL,"
		"PRIMARY KEY(chat,id),UNIQUE(chat,random_id)) WITHOUT ROWID");
}

bool MigrateInboundQueue(tdesktop_sqlite3 *handle) {
	auto rows = sql::Prepare(
		handle,
		"SELECT chat,id,value FROM records WHERE kind=10 ORDER BY chat,id");
	auto insert = sql::Prepare(
		handle,
		"INSERT INTO deferred_inbound(chat,id,random_id,value) "
		"SELECT ?1,?2,?3,?4 FROM records "
		"WHERE chat=?1 AND kind=11 AND id=?3 AND value=x'31'");
	if (!rows || !insert) {
		return false;
	}
	while (true) {
		const auto step = tdesktop_sqlite3_step(rows.get());
		if (step == SQLITE_DONE) {
			break;
		} else if (step != SQLITE_ROW
			|| tdesktop_sqlite3_column_bytes(rows.get(), 2) < 12) {
			return false;
		}
		const auto bytes = static_cast<const uchar*>(
			tdesktop_sqlite3_column_blob(rows.get(), 2));
		const auto randomId = qFromLittleEndian<qint64>(
			bytes + sizeof(quint32));
		if (tdesktop_sqlite3_bind_value(
			insert.get(),
			1,
			tdesktop_sqlite3_column_value(rows.get(), 0)) != SQLITE_OK
			|| tdesktop_sqlite3_bind_value(
				insert.get(),
				2,
				tdesktop_sqlite3_column_value(rows.get(), 1)) != SQLITE_OK
			|| tdesktop_sqlite3_bind_int64(
				insert.get(),
				3,
				randomId) != SQLITE_OK
			|| tdesktop_sqlite3_bind_value(
				insert.get(),
				4,
				tdesktop_sqlite3_column_value(rows.get(), 2)) != SQLITE_OK
			|| tdesktop_sqlite3_step(insert.get()) != SQLITE_DONE
			|| tdesktop_sqlite3_changes(handle) != 1
			|| tdesktop_sqlite3_reset(insert.get()) != SQLITE_OK) {
			return false;
		}
	}
	auto counts = sql::Prepare(
		handle,
		"SELECT (SELECT count(*) FROM deferred_inbound)="
		"(SELECT count(*) FROM records WHERE kind=11)");
	if (!counts
		|| tdesktop_sqlite3_step(counts.get()) != SQLITE_ROW
		|| !tdesktop_sqlite3_column_int(counts.get(), 0)) {
		return false;
	}
	counts.reset();
	return sql::Execute(handle, "DELETE FROM records WHERE kind IN (10,11)");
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

auto SecretChatDatabase::deferredInbound(quint64 chat, int limit) const
-> std::optional<std::vector<Record>> {
	auto rows = sql::Prepare(
		_handle,
		"SELECT id,value FROM deferred_inbound "
		"WHERE chat=? ORDER BY id LIMIT ?");
	if (!rows
		|| tdesktop_sqlite3_bind_int64(rows.get(), 1, chat) != SQLITE_OK
		|| tdesktop_sqlite3_bind_int(rows.get(), 2, limit) != SQLITE_OK) {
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
			QByteArray(
				static_cast<const char*>(
				tdesktop_sqlite3_column_blob(rows.get(), 1)),
				tdesktop_sqlite3_column_bytes(rows.get(), 1)),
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
