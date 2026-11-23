#include "storage/details/storage_secret_chat_database.h"

#include "base/debug_log.h"
#include "secret_chats/secret_chats_encryption.h"
#include "td_sqlcipher/sqlite3.h"

#include <QtCore/QDir>
#include <QtCore/QFileInfo>
#include <algorithm>
#include <array>
#include <string_view>

namespace Storage::details {
namespace {

constexpr auto kZeroingVfsName = "secret_chats_zeroing";

auto PlatformVfs = (tdesktop_sqlite3_vfs*)nullptr;
tdesktop_sqlite3_vfs ZeroingVfs;

[[nodiscard]] int JournalOpenFlag(const char *path) {
	const auto view = std::string_view(path);
	const auto separator = view.find_last_of("/\\");
	const auto name = (separator == std::string_view::npos)
		? view
		: view.substr(separator + 1);
	if (name.ends_with("-journal")) {
		return SQLITE_OPEN_MAIN_JOURNAL;
	}
	constexpr auto kSuperJournalTail = std::string_view::size_type(12);
	const auto super = name.rfind("-mj");
	return (super != std::string_view::npos
		&& name.size() - super == kSuperJournalTail)
		? SQLITE_OPEN_SUPER_JOURNAL
		: 0;
}

[[nodiscard]] bool ZeroFile(const char *path, int openFlag) {
	auto storage = std::make_unique<char[]>(PlatformVfs->szOsFile);
	const auto file = reinterpret_cast<tdesktop_sqlite3_file*>(
		storage.get());
	const auto opened = PlatformVfs->xOpen(
		PlatformVfs,
		path,
		file,
		SQLITE_OPEN_READWRITE | openFlag,
		nullptr);
	if (!file->pMethods) {
		return false;
	}
	const auto close = gsl::finally(
		[&] { file->pMethods->xClose(
		file); });
	auto size = tdesktop_sqlite3_int64(0);
	if (opened != SQLITE_OK
		|| file->pMethods->xFileSize(file, &size) != SQLITE_OK) {
		return false;
	}
	static const auto zeros = std::array<char, 65536>();
	for (auto offset = tdesktop_sqlite3_int64(0); offset < size;) {
		const auto chunk = int(
			std::min<tdesktop_sqlite3_int64>(
				size - offset,
				zeros.size()));
		if (file->pMethods->xWrite(
			file,
			zeros.data(),
			chunk,
			offset) != SQLITE_OK) {
			return false;
		}
		offset += chunk;
	}
	return file->pMethods->xSync(file, SQLITE_SYNC_FULL) == SQLITE_OK;
}

int DeleteZeroingJournal(
		tdesktop_sqlite3_vfs*,
		const char *path,
		int syncDirectory) {
	if (const auto openFlag = JournalOpenFlag(path)) {
		auto exists = 0;
		if (PlatformVfs->xAccess(
			PlatformVfs,
			path,
			SQLITE_ACCESS_EXISTS,
			&exists) != SQLITE_OK
			|| (exists && !ZeroFile(path, openFlag))) {
			return SQLITE_IOERR_DELETE;
		}
	}
	return PlatformVfs->xDelete(PlatformVfs, path, syncDirectory);
}

[[nodiscard]] const char *RegisterZeroingVfs() {
	static const auto name = []() -> const char* {
		PlatformVfs = tdesktop_sqlite3_vfs_find(nullptr);
		if (!PlatformVfs) {
			return nullptr;
		}
		ZeroingVfs = *PlatformVfs;
		ZeroingVfs.zName = kZeroingVfsName;
		ZeroingVfs.xDelete = &DeleteZeroingJournal;
		return (tdesktop_sqlite3_vfs_register(
			&ZeroingVfs,
			0) == SQLITE_OK)
			? kZeroingVfsName
			: nullptr;
	}();
	return name;
}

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

[[nodiscard]] QByteArray EncodeKey(const QByteArray &subkey, int offset) {
	auto encoded = QByteArray("x'");
	encoded.reserve(67);
	constexpr auto kHex = "0123456789abcdef";
	for (auto i = 0; i != 32; ++i) {
		const auto byte = static_cast<unsigned char>(
			subkey[offset + i]);
		encoded.append(kHex[byte >> 4]).append(kHex[byte & 15]);
	}
	encoded.append(char(39));
	return encoded;
}

[[nodiscard]] int Scalar(tdesktop_sqlite3 *handle, const char *sql) {
	auto statement = Prepare(handle, sql);
	return (statement
		&& tdesktop_sqlite3_step(
		statement.get()) == SQLITE_ROW)
		? tdesktop_sqlite3_column_int(statement.get(), 0)
		: -1;
}

[[nodiscard]] bool GenerationsMatch(tdesktop_sqlite3 *handle) {
	const auto match = Scalar(
		handle,
		"SELECT EXISTS(SELECT 1 FROM main.generation m"
		" JOIN witness.generation w ON w.id=m.id AND w.stamp=m.stamp"
		" WHERE m.id=1 AND typeof(m.stamp)='blob' AND "
		"length(m.stamp)=32)");
	if (match == 0) {
		LOG(
			("SecretChats Error: the database generation differs "
				"from its "
			"witness."));
	}
	return match == 1;
}

[[nodiscard]] bool AttachWitness(
		tdesktop_sqlite3 *handle,
		const QByteArray &path,
		const QByteArray &subkey) {
	auto key = EncodeKey(subkey, 32);
	const auto wipe = gsl::finally(
		[&] { SecretChats::WipeAndClear(
		key); });
	auto attach = Prepare(handle, "ATTACH DATABASE ? AS witness KEY ?");
	return attach
		&& tdesktop_sqlite3_bind_text(
		attach.get(),
		1,
		path.constData(),
		path.size(),
		SQLITE_TRANSIENT) == SQLITE_OK
		&& tdesktop_sqlite3_bind_text(
			attach.get(),
			2,
			key.constData(),
			key.size(),
			SQLITE_TRANSIENT) == SQLITE_OK
		&& tdesktop_sqlite3_step(attach.get()) == SQLITE_DONE;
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
	bool allowCreate,
	bool upgradePrototype)
-> std::unique_ptr<SecretChatDatabase> {
	if (subkey.size() != 64) {
		return nullptr;
	}
	auto handle = (tdesktop_sqlite3*)nullptr;
	const auto vfs = RegisterZeroingVfs();
	if (!vfs) {
		return nullptr;
	}
	const auto file = QFileInfo(path);
	const auto directory = file.dir().canonicalPath();
	if (directory.isEmpty()) {
		return nullptr;
	}
	const auto resolved = QDir(
		directory).filePath(
		file.fileName()).toUtf8();
	const auto witness = resolved + ".anchor";
	if ((!file.exists() && QFile::exists(QString::fromUtf8(witness)))
		|| QFileInfo(QString::fromUtf8(witness)).isSymLink()) {
		return nullptr;
	}
	const auto opened = tdesktop_sqlite3_open_v2(
		resolved.constData(),
		&handle,
		SQLITE_OPEN_READWRITE | ((allowCreate || upgradePrototype)
			? SQLITE_OPEN_CREATE : 0) | SQLITE_OPEN_NOFOLLOW,
		vfs);
	auto result = std::unique_ptr<SecretChatDatabase>(
		new SecretChatDatabase(handle));
	if (opened != SQLITE_OK) {
		return nullptr;
	}
	if (!Execute(handle, "PRAGMA cipher_memory_security=ON")) {
		return nullptr;
	}
	auto encoded = EncodeKey(subkey, 0);
	const auto keyed = tdesktop_sqlite3_key(
		handle,
		encoded.constData(),
		encoded.size());
	SecretChats::WipeAndClear(encoded);
	if (keyed != SQLITE_OK) {
		return nullptr;
	}
	if (Scalar(handle, "PRAGMA cipher_memory_security") != 1) {
		return nullptr;
	}
	const auto schema = Scalar(handle, "PRAGMA main.user_version");
	if (schema == 2 && !QFile::exists(QString::fromUtf8(witness))) {
		LOG(
			("SecretChats Error: the database generation witness "
				"is missing."));
		return nullptr;
	}
	if ((schema != 2
		&& !(schema == 1 && upgradePrototype)
		&& !(schema == 0 && allowCreate))
		|| !AttachWitness(handle, witness, subkey)) {
		return nullptr;
	}
	for (const auto pragma : {
		"PRAGMA main.journal_mode",
		"PRAGMA witness.journal_mode"
	}) {
		auto journal = Prepare(handle, pragma);
		if (!journal
			|| tdesktop_sqlite3_step(journal.get()) != SQLITE_ROW
			|| Blob(journal, 0) != "delete") {
			return nullptr;
		}
	}
	if (!Execute(
		handle,
		"PRAGMA main.synchronous=FULL; PRAGMA "
		"witness.synchronous=FULL;"
			"PRAGMA fullfsync=ON; PRAGMA secure_delete=ON; "
			"PRAGMA "
				"trusted_schema=OFF;")) {
		return nullptr;
	}
	const auto valid = [&] {
		return Scalar(handle, "PRAGMA witness.user_version") == 2
			&& GenerationsMatch(handle)
			&& bool(
				Prepare(
				handle,
				"SELECT chat,kind,id,value FROM main.records "
				"LIMIT 0"));
	};
	if (schema == 2) {
		return valid() ? std::move(result) : nullptr;
	}
	if (!Execute(handle, "BEGIN IMMEDIATE")) {
		return nullptr;
	}
	const auto current = Scalar(handle, "PRAGMA main.user_version");
	if (current == 2) {
		return valid()
			&& Execute(
			handle,
			"COMMIT") ? std::move(result) : nullptr;
	}
	if (current != schema
		|| Scalar(
		handle,
		"SELECT count(*) FROM witness.sqlite_schema") != 0
		|| (current == 0
			&& Scalar(
			handle,
			"SELECT count(*) FROM main.sqlite_schema") != 0)) {
		return nullptr;
	}
	if (!current
		&& !Execute(
		handle,
		"CREATE TABLE records("
			"chat INTEGER NOT NULL,kind INTEGER NOT NULL,id "
			"INTEGER NOT NULL,"
			"value BLOB NOT NULL,PRIMARY KEY(chat,kind,id)) "
			"WITHOUT ROWID;"
			"CREATE INDEX session_chats ON records(chat) WHERE "
			"kind=1;")) {
		return nullptr;
	}
	const auto initialized = Execute(
		handle,
		"CREATE TABLE main.generation(id INTEGER PRIMARY KEY "
			"CHECK(id=1),stamp BLOB NOT NULL);"
		"CREATE TABLE witness.generation(id INTEGER PRIMARY KEY "
			"CHECK(id=1),stamp BLOB NOT NULL);"
		"INSERT INTO main.generation VALUES(1,randomblob(32));"
		"INSERT INTO witness.generation SELECT * FROM "
		"main.generation;"
		"PRAGMA main.user_version=2; PRAGMA witness.user_version=2;")
		&& valid()
		&& Execute(handle, "COMMIT");
	return initialized ? std::move(result) : nullptr;
}

bool SecretChatDatabase::transaction(const std::function<bool()> &operation) {
	if (_inTransaction) {
		if (_rollback || tdesktop_sqlite3_get_autocommit(_handle)) {
			return false;
		}
		const auto ok = operation();
		_rollback = _rollback
			|| !ok
			|| tdesktop_sqlite3_get_autocommit(_handle);
		return !_rollback;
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
	const auto before = tdesktop_sqlite3_total_changes64(_handle);
	if (!GenerationsMatch(_handle)
		|| !operation()
		|| _rollback
		|| tdesktop_sqlite3_get_autocommit(_handle)) {
		return false;
	}
	if (tdesktop_sqlite3_total_changes64(_handle) != before
		&& !Execute(
			_handle,
			"UPDATE main.generation SET stamp=randomblob(32) "
			"WHERE id=1;"
			"UPDATE witness.generation SET stamp=(SELECT stamp "
			"FROM "
				"main.generation WHERE id=1) WHERE id=1;")) {
		return false;
	}
	return Execute(_handle, "COMMIT");
}

bool SecretChatDatabase::write(tdesktop_sqlite3_stmt *statement) {
	const auto step = [&] {
		return tdesktop_sqlite3_step(statement) == SQLITE_DONE; };
	return transaction(step);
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
		&& write(statement.get());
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
		&& write(statement.get());
}

bool SecretChatDatabase::clear(quint64 chat, Collection kind) {
	auto statement = Prepare(
		_handle,
		"DELETE FROM records WHERE chat=? AND kind=?");
	return Bind(statement, chat, kind) && write(statement.get());
}

bool SecretChatDatabase::removeChat(quint64 chat) {
	auto statement = Prepare(_handle, "DELETE FROM records WHERE chat=?");
	return statement
		&& tdesktop_sqlite3_bind_int64(
		statement.get(),
		1,
		chat) == SQLITE_OK
		&& write(statement.get());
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

auto SecretChatDatabase::readSession(quint64 chat) const
-> std::optional<std::pair<QByteArray, QByteArray>> {
	auto statement = Prepare(
		_handle,
		"SELECT s.value,k.value FROM records s JOIN records k"
		" ON k.chat=s.chat AND k.id=s.id AND k.kind=?3"
		" WHERE s.chat=?1 AND s.kind=?2 AND s.id=0");
	if (!Bind(statement, chat, Collection::Session)
		|| tdesktop_sqlite3_bind_int(
			statement.get(),
			3,
			int(Collection::Keys)) != SQLITE_OK
		|| tdesktop_sqlite3_step(statement.get()) != SQLITE_ROW
		|| !tdesktop_sqlite3_column_bytes(statement.get(), 0)
		|| !tdesktop_sqlite3_column_bytes(statement.get(), 1)) {
		return std::nullopt;
	}
	return std::pair(Blob(statement, 0), Blob(statement, 1));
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
