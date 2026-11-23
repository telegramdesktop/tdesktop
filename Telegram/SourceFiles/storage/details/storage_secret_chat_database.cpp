#include "storage/details/storage_secret_chat_database.h"

#include "secret_chats/secret_chats_encryption.h"
#include "td_sqlcipher/sqlite3.h"

#include <QtCore/QDir>
#include <QtCore/QFileInfo>

namespace Storage::details {
namespace {

using Statement = std::unique_ptr<
	tdesktop_sqlite3_stmt,
	decltype(&tdesktop_sqlite3_finalize)>;

[[nodiscard]] Statement Prepare(tdesktop_sqlite3 *handle, const char *sql) {
	tdesktop_sqlite3_stmt *statement = nullptr;
	tdesktop_sqlite3_prepare_v2(handle, sql, -1, &statement, nullptr);
	return Statement(statement, &tdesktop_sqlite3_finalize);
}

[[nodiscard]] bool Execute(tdesktop_sqlite3 *handle, const char *sql) {
	return tdesktop_sqlite3_exec(
		handle,
		sql,
		nullptr,
		nullptr,
		nullptr) == SQLITE_OK;
}

[[nodiscard]] bool Bind(
		const Statement &statement,
		quint64 chat,
		SecretChatDatabase::Collection kind) {
	return statement
		&& tdesktop_sqlite3_bind_int64(
			statement.get(),
			1,
			chat) == SQLITE_OK
		&& tdesktop_sqlite3_bind_int(
			statement.get(),
			2,
			int(kind)) == SQLITE_OK;
}

[[nodiscard]] QByteArray Blob(const Statement &statement, int column) {
	const auto data = tdesktop_sqlite3_column_blob(
		statement.get(),
		column);
	const auto size = tdesktop_sqlite3_column_bytes(
		statement.get(),
		column);
	return QByteArray(static_cast<const char*>(data), size);
}

} // namespace

SecretChatDatabase::SecretChatDatabase(tdesktop_sqlite3 *handle)
: _handle(handle) {
}

SecretChatDatabase::~SecretChatDatabase() {
	tdesktop_sqlite3_close(_handle);
}

auto SecretChatDatabase::Open(
	const QString &path,
	const QByteArray &subkey,
	bool allowCreate)
-> std::unique_ptr<SecretChatDatabase> {
	if (subkey.size() != 64) {
		return nullptr;
	}
	auto handle = (tdesktop_sqlite3*)nullptr;
	const auto file = QFileInfo(path);
	const auto directory = file.dir().canonicalPath();
	if (directory.isEmpty()) {
		return nullptr;
	}
	const auto resolved = QDir(
		directory).filePath(
		file.fileName()).toUtf8();
	const auto opened = tdesktop_sqlite3_open_v2(
		resolved.constData(),
		&handle,
		SQLITE_OPEN_READWRITE | (allowCreate ? SQLITE_OPEN_CREATE
			: 0) | SQLITE_OPEN_NOFOLLOW,
		nullptr);
	auto result = std::unique_ptr<SecretChatDatabase>(
		new SecretChatDatabase(handle));
	if (opened != SQLITE_OK) {
		return nullptr;
	}
	auto encoded = QByteArray("x'");
	encoded.reserve(67);
	constexpr auto kHex = "0123456789abcdef";
	for (auto i = 0; i != 32; ++i) {
		const auto byte = static_cast<unsigned char>(subkey[i]);
		encoded.append(kHex[byte >> 4]).append(kHex[byte & 15]);
	}
	encoded.append('\'');
	const auto keyed = tdesktop_sqlite3_key(
		handle,
		encoded.constData(),
		encoded.size());
	SecretChats::WipeAndClear(encoded);
	if (keyed != SQLITE_OK) {
		return nullptr;
	}
	auto existing = false;
	{
		auto version = Prepare(handle, "PRAGMA user_version");
		if (!version
			|| tdesktop_sqlite3_step(
			version.get()) != SQLITE_ROW) {
			return nullptr;
		}
		const auto schema = tdesktop_sqlite3_column_int(
			version.get(),
			0);
		if (schema != 1 && (schema != 0 || !allowCreate)) {
			return nullptr;
		}
		existing = (schema == 1);
		version.reset();
		if (!schema) {
			auto tables = Prepare(
				handle,
				"SELECT count(*) FROM sqlite_schema");
			if (!tables
				|| tdesktop_sqlite3_step(
					tables.get()) != SQLITE_ROW
				|| tdesktop_sqlite3_column_int(
					tables.get(),
					0)) {
				return nullptr;
			}
		}
		auto journal = Prepare(handle, "PRAGMA journal_mode=DELETE");
		if (!journal
			|| tdesktop_sqlite3_step(journal.get()) != SQLITE_ROW
			|| Blob(journal, 0) != "delete") {
			return nullptr;
		}
	}
	if (!Execute(
		handle,
		"PRAGMA synchronous=FULL; PRAGMA fullfsync=ON;"
			"PRAGMA secure_delete=ON; PRAGMA "
			"trusted_schema=OFF;")) {
		return nullptr;
	}
	const auto validSchema = [&] {
		const auto query = Prepare(
			handle,
			"SELECT chat,kind,id,value FROM records LIMIT 0");
		return bool(query);
	};
	if (existing) {
		return validSchema() ? std::move(result) : nullptr;
	}
	const auto initialized = result->transaction(
		[&] {
		auto version = Prepare(handle, "PRAGMA user_version");
		if (!version
			|| tdesktop_sqlite3_step(
			version.get()) != SQLITE_ROW) {
			return false;
		}
		const auto current = tdesktop_sqlite3_column_int(
			version.get(),
			0);
		version.reset();
		if (current == 1) {
			return validSchema();
		} else if (current != 0) {
			return false;
		}
		return Execute(
			handle,
			"CREATE TABLE records("
			"chat INTEGER NOT NULL, kind INTEGER NOT NULL, id "
			"INTEGER "
				"NOT NULL,"
			"value BLOB NOT NULL, PRIMARY KEY(chat,kind,id)) "
			"WITHOUT ROWID;"
			"CREATE INDEX session_chats ON records(chat) WHERE "
			"kind=1;"
			"PRAGMA user_version=1;");
	});
	return initialized ? std::move(result) : nullptr;
}

bool SecretChatDatabase::transaction(const std::function<bool()> &operation) {
	if (_inTransaction) {
		const auto ok = operation();
		_rollback = _rollback || !ok;
		return ok;
	}
	if (!Execute(_handle, "BEGIN IMMEDIATE")) {
		return false;
	}
	_inTransaction = true;
	_rollback = false;
	const auto done = gsl::finally([&] {
		if (!tdesktop_sqlite3_get_autocommit(_handle)) {
			(void)Execute(_handle, "ROLLBACK");
		}
		_inTransaction = false;
	});
	return operation() && !_rollback && Execute(_handle, "COMMIT");
}

bool SecretChatDatabase::put(
		quint64 chat,
	Collection kind,
	qint64 id,
	const QByteArray &value) {
	auto statement = Prepare(
		_handle,
		"INSERT INTO records VALUES(?,?,?,?) ON "
		"CONFLICT(chat,kind,id)"
		" DO UPDATE SET value=excluded.value");
	return Bind(statement, chat, kind)
		&& tdesktop_sqlite3_bind_int64(
			statement.get(),
			3,
			id) == SQLITE_OK
		&& tdesktop_sqlite3_bind_blob64(
			statement.get(),
			4,
			value.constData(),
			value.size(),
			SQLITE_TRANSIENT) == SQLITE_OK
		&& tdesktop_sqlite3_step(statement.get()) == SQLITE_DONE;
}

bool SecretChatDatabase::erase(quint64 chat, Collection kind, qint64 id) {
	auto statement = Prepare(
		_handle,
		"DELETE FROM records WHERE chat=? AND kind=? AND id=?");
	return Bind(statement, chat, kind)
		&& tdesktop_sqlite3_bind_int64(
			statement.get(),
			3,
			id) == SQLITE_OK
		&& tdesktop_sqlite3_step(statement.get()) == SQLITE_DONE;
}

bool SecretChatDatabase::clear(quint64 chat, Collection kind) {
	auto statement = Prepare(
		_handle,
		"DELETE FROM records WHERE chat=? AND kind=?");
	return Bind(
		statement,
		chat,
		kind)
		&& tdesktop_sqlite3_step(statement.get()) == SQLITE_DONE;
}

bool SecretChatDatabase::removeChat(quint64 chat) {
	auto statement = Prepare(_handle, "DELETE FROM records WHERE chat=?");
	return statement
		&& tdesktop_sqlite3_bind_int64(
		statement.get(),
		1,
		chat) == SQLITE_OK
		&& tdesktop_sqlite3_step(statement.get()) == SQLITE_DONE;
}

auto SecretChatDatabase::get(quint64 chat, Collection kind, qint64 id) const
-> std::optional<QByteArray> {
	auto statement = Prepare(
		_handle,
		"SELECT value FROM records WHERE chat=? AND kind=? AND id=?");
	if (!Bind(statement, chat, kind)
		|| tdesktop_sqlite3_bind_int64(
			statement.get(),
			3,
			id) != SQLITE_OK) {
		return std::nullopt;
	}
	const auto step = tdesktop_sqlite3_step(statement.get());
	if (step == SQLITE_ROW) {
		_payloadRowsRead += (kind == Collection::Payload);
		return Blob(statement, 0);
	} else if (step == SQLITE_DONE) {
		return QByteArray();
	}
	return std::nullopt;
}

auto SecretChatDatabase::list(quint64 chat, Collection kind) const
-> std::optional<std::vector<Record>> {
	auto statement = Prepare(
		_handle,
		"SELECT id,value FROM records WHERE chat=? AND kind=? ORDER "
		"BY id");
	if (!Bind(statement, chat, kind)) {
		return std::nullopt;
	}
	auto result = std::vector<Record>();
	while (true) {
		const auto step = tdesktop_sqlite3_step(statement.get());
		if (step == SQLITE_DONE) {
			return result;
		} else if (step != SQLITE_ROW) {
			return std::nullopt;
		}
		_payloadRowsRead += (kind == Collection::Payload);
		result.push_back({
			tdesktop_sqlite3_column_int64(statement.get(), 0),
			Blob(statement, 1)
		});
	}
}

auto SecretChatDatabase::chats() const
	-> std::optional<std::vector<quint64>> {
	auto statement = Prepare(
		_handle,
		"SELECT chat FROM records WHERE kind=1 AND id=0 ORDER BY "
		"chat");
	if (!statement) {
		return std::nullopt;
	}
	auto result = std::vector<quint64>();
	while (true) {
		const auto step = tdesktop_sqlite3_step(statement.get());
		if (step == SQLITE_DONE) {
			return result;
		} else if (step != SQLITE_ROW) {
			return std::nullopt;
		}
		const auto chatKey = tdesktop_sqlite3_column_int64(
			statement.get(),
			0);
		result.push_back(quint64(chatKey));
	}
}

} // namespace Storage::details
