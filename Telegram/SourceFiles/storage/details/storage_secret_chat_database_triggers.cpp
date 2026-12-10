#include "storage/details/storage_secret_chat_database_triggers.h"

#include "storage/details/storage_secret_chat_database_sql.h"

namespace Storage::details {

bool InstallContentTriggers(
		tdesktop_sqlite3 *handle,
		bool hasSearch) {
	auto sql = QByteArray(
		"CREATE TEMP TRIGGER content_insert AFTER INSERT ON "
			"main.records BEGIN"
		" UPDATE witness.generation SET content=secret_chats_fold("
		"content,new.chat,new.kind,new.id,new.value) WHERE id=1; END;"
		"CREATE TEMP TRIGGER content_delete AFTER DELETE ON "
			"main.records BEGIN"
		" UPDATE witness.generation SET content=secret_chats_fold("
		"content,old.chat,old.kind,old.id,old.value) WHERE id=1; END;"
		"CREATE TEMP TRIGGER content_update AFTER UPDATE ON "
			"main.records BEGIN"
		" UPDATE witness.generation SET "
			"content=secret_chats_fold(secret_chats_fold("
		"content,old.chat,old.kind,old.id,old.value),"
		"new.chat,new.kind,new.id,new.value) WHERE id=1; END;"
		"CREATE TEMP TRIGGER inbound_insert AFTER "
		"INSERT ON main.deferred_inbound BEGIN "
		"UPDATE witness.generation SET "
		"content=secret_chats_fold(content,new.chat,10,new.id,"
		"CAST(printf('%016llx',new.random_id)||new.value "
		"AS BLOB)) WHERE id=1; END;"
		"CREATE TEMP TRIGGER inbound_delete AFTER "
		"DELETE ON main.deferred_inbound BEGIN "
		"UPDATE witness.generation SET "
		"content=secret_chats_fold(content,old.chat,10,old.id,"
		"CAST(printf('%016llx',old.random_id)||old.value "
		"AS BLOB)) WHERE id=1; END;");
	if (hasSearch) {
		sql += "CREATE TEMP TRIGGER search_row_insert AFTER "
			"INSERT ON main.search_rows BEGIN "
			"UPDATE witness.generation SET "
			"content=secret_chats_fold(content,new.chat,11,new.id,"
			"CAST(new.msg AS BLOB)) WHERE id=1; END;"
			"CREATE TEMP TRIGGER search_row_delete AFTER "
			"DELETE ON main.search_rows BEGIN "
			"UPDATE witness.generation SET "
			"content=secret_chats_fold(content,old.chat,11,old.id,"
			"CAST(old.msg AS BLOB)) WHERE id=1; END;"
			"CREATE TEMP TRIGGER search_row_update AFTER "
			"UPDATE ON main.search_rows BEGIN "
			"UPDATE witness.generation SET "
			"content=secret_chats_fold(secret_chats_fold("
			"content,old.chat,11,old.id,CAST(old.msg AS BLOB)),"
			"new.chat,11,new.id,CAST(new.msg AS BLOB)) "
			"WHERE id=1; END;";
	}
	return sql::Execute(handle, sql.constData());
}

bool FoldSearchText(
		tdesktop_sqlite3 *handle,
		qint64 rowid,
		const QByteArray &text) {
	auto statement = sql::Prepare(
		handle,
		"UPDATE witness.generation SET "
		"content=secret_chats_fold(content,0,14,?1,?2) WHERE id=1");
	return statement
		&& tdesktop_sqlite3_bind_int64(statement.get(), 1, rowid) == SQLITE_OK
		&& tdesktop_sqlite3_bind_blob(
			statement.get(),
			2,
			text.constData(),
			text.size(),
			SQLITE_STATIC) == SQLITE_OK
		&& tdesktop_sqlite3_step(statement.get()) == SQLITE_DONE;
}

} // namespace Storage::details
