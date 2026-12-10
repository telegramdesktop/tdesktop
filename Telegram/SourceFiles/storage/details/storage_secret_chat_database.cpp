#include "storage/details/storage_secret_chat_database.h"

#include "base/debug_log.h"
#include "base/openssl_help.h"
#include "secret_chats/secret_chats_encryption.h"
#include "secret_chats/secret_chats_store.h"
#include "storage/details/storage_secret_chat_database_deadline.h"
#include "storage/details/storage_secret_chat_database_heads.h"
#include "storage/details/storage_secret_chat_database_inbound.h"
#include "storage/details/storage_secret_chat_database_sql.h"
#include "storage/details/storage_secret_chat_database_triggers.h"

#include <QtCore/QDir>
#include <QtCore/QFileInfo>
#include <openssl/crypto.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <string_view>
#if defined(Q_OS_WIN)
#include "windows.h"
#elif defined(Q_OS_UNIX)
#include "fcntl.h"
#include "sys/stat.h"
#include "unistd.h"
#endif

namespace Storage::details {
namespace {

constexpr auto kZeroingVfsName = "secret_chats_zeroing";
constexpr auto kFoldFunctionName = "secret_chats_fold";
constexpr auto kContentKeyLabel = std::string_view(
	"secret_chats.content_set.v1");
constexpr auto kDigestSize = 32;

using Digest = std::array<unsigned char, kDigestSize>;
using Kind = SecretChatDatabase::Collection;

static_assert(int(Kind::Head) == 3);
static_assert(int(Kind::Payload) == 4);
static_assert(int(Kind::RecordKey) == 5);

constexpr auto kCreateDeadlineIndex
	= "CREATE INDEX history_deadlines ON "
		"records(chat,secret_chat_deadline(value),id)"
	" WHERE kind=3 AND secret_chat_deadline(value)>0";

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

[[nodiscard]] bool ZeroFile(const char *path) {
	static const char zeros[65536] = {};
	auto size = tdesktop_sqlite3_int64(0);
	const auto zeroRange = [&](const auto &writeAt) {
		for (auto offset = tdesktop_sqlite3_int64(0); offset != size;) {
			const auto remaining = size - offset;
			const auto chunk
				= (remaining >= tdesktop_sqlite3_int64(sizeof(zeros)))
				? int(sizeof(zeros))
				: int(remaining);
			if (!writeAt(offset, zeros, chunk)) {
				return false;
			}
			offset += chunk;
		}
		return true;
	};
#if defined(Q_OS_WIN)
	const auto wide = QString::fromUtf8(path).toStdWString();
	const auto raw = CreateFileW(
		wide.c_str(),
		GENERIC_READ | GENERIC_WRITE,
		FILE_SHARE_READ | FILE_SHARE_WRITE,
		nullptr,
		OPEN_EXISTING,
		FILE_FLAG_OPEN_REPARSE_POINT,
		nullptr);
	if (raw == INVALID_HANDLE_VALUE) {
		return false;
	}
	const auto close = gsl::finally([&] { CloseHandle(raw); });
	auto tag = FILE_ATTRIBUTE_TAG_INFO();
	if (!GetFileInformationByHandleEx(
			raw,
			FileAttributeTagInfo,
			&tag,
			DWORD(sizeof(tag)))
		|| (tag.FileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT
			| FILE_ATTRIBUTE_DIRECTORY))) {
		return false;
	}
	auto large = LARGE_INTEGER();
	if (!GetFileSizeEx(raw, &large)) {
		return false;
	}
	size = large.QuadPart;
	const auto zeroed = zeroRange([&](
			tdesktop_sqlite3_int64 offset,
			const char *data,
			int chunk) {
		auto position = LARGE_INTEGER();
		position.QuadPart = offset;
		if (!SetFilePointerEx(raw, position, nullptr, FILE_BEGIN)) {
			return false;
		}
		auto writtenTotal = DWORD(0);
		while (writtenTotal != DWORD(chunk)) {
			auto written = DWORD(0);
			if (!WriteFile(
					raw,
					data + writtenTotal,
					DWORD(chunk) - writtenTotal,
					&written,
					nullptr)
				|| !written) {
				return false;
			}
			writtenTotal += written;
		}
		return true;
	});
	return zeroed && FlushFileBuffers(raw) != FALSE;
#elif defined(Q_OS_UNIX)
	const auto descriptor = ::open(path, O_RDWR | O_NOFOLLOW);
	if (descriptor == -1) {
		return false;
	}
	const auto close = gsl::finally([&] { ::close(descriptor); });
	struct stat info;
	if (::fstat(descriptor, &info) != 0 || !S_ISREG(info.st_mode)) {
		return false;
	}
	size = tdesktop_sqlite3_int64(info.st_size);
	const auto zeroed = zeroRange([&](
			tdesktop_sqlite3_int64 offset,
			const char *data,
			int chunk) {
		auto writtenTotal = int(0);
		while (writtenTotal != chunk) {
			const auto written = ::pwrite(
				descriptor,
				data + writtenTotal,
				chunk - writtenTotal,
				off_t(offset + writtenTotal));
			if (written == -1 || written == 0) {
				return false;
			}
			writtenTotal += int(written);
		}
		return true;
	});
	return zeroed && ::fsync(descriptor) == 0;
#else
	return false;
#endif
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
			|| (exists && !ZeroFile(path))) {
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

using sql::Execute;
using sql::Prepare;
using sql::Statement;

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

[[nodiscard]] bool ContentKind(qint64 kind) {
	return kind != qint64(Kind::Payload);
}

[[nodiscard]] QByteArray DeriveContentKey(const QByteArray &subkey) {
	auto mac = openssl::HmacSha256(
		bytes::make_span(subkey.constData() + 32, 32),
		bytes::make_span(
			kContentKeyLabel.data(),
			kContentKeyLabel.size()));
	const auto wipe = gsl::finally([&] {
		OPENSSL_cleanse(mac.data(), mac.size());
	});
	return QByteArray(
		reinterpret_cast<const char*>(
		mac.data()),
		mac.size());
}

void FoldRow(
		const QByteArray &key,
		Digest &digest,
		qint64 chat,
		qint64 kind,
		qint64 id,
		const void *value,
		int size) {
	if (!ContentKind(kind)) {
		return;
	}
	auto data = QByteArray();
	data.reserve(3 * sizeof(quint64) + size);
	for (const auto number : { quint64(
		chat), quint64(
		kind), quint64(
		id) }) {
		for (auto shift = 56; shift >= 0; shift -= 8) {
			data.append(char((number >> shift) & 0xFF));
		}
	}
	if (size > 0) {
		data.append(static_cast<const char*>(value), size);
	}
	const auto mac = openssl::HmacSha256(
		bytes::make_span(key.constData(), key.size()),
		bytes::make_span(data.constData(), data.size()));
	SecretChats::WipeAndClear(data);
	for (auto i = 0; i != kDigestSize; ++i) {
		digest[i] ^= static_cast<unsigned char>(mac[i]);
	}
}

void FoldContent(
		tdesktop_sqlite3_context *context,
		int count,
		tdesktop_sqlite3_value **arguments) {
	const auto key = static_cast<const QByteArray*>(
		tdesktop_sqlite3_user_data(context));
	if (count != 5
		|| tdesktop_sqlite3_value_type(arguments[0]) != SQLITE_BLOB
		|| tdesktop_sqlite3_value_type(arguments[4]) != SQLITE_BLOB
		|| tdesktop_sqlite3_value_bytes(
			arguments[0]) != kDigestSize) {
		tdesktop_sqlite3_result_error(
			context,
			"invalid content fold",
			-1);
		return;
	}
	auto digest = Digest();
	std::memcpy(
		digest.data(),
		tdesktop_sqlite3_value_blob(arguments[0]),
		kDigestSize);
	const auto value = tdesktop_sqlite3_value_blob(arguments[4]);
	FoldRow(
		*key,
		digest,
		tdesktop_sqlite3_value_int64(arguments[1]),
		tdesktop_sqlite3_value_int64(arguments[2]),
		tdesktop_sqlite3_value_int64(arguments[3]),
		value,
		tdesktop_sqlite3_value_bytes(arguments[4]));
	tdesktop_sqlite3_result_blob(
		context,
		digest.data(),
		kDigestSize,
		SQLITE_TRANSIENT);
}

[[nodiscard]] std::optional<Digest> ScanContent(
		tdesktop_sqlite3 *handle,
		const QByteArray &key,
		bool hasQueue,
		bool hasSearch) {
	auto sql
		= "SELECT chat,kind,id,value FROM main.records WHERE kind<>"
		+ QByteArray::number(int(Kind::Payload));
	if (hasQueue) {
		sql += " UNION ALL SELECT chat,10,id,"
			"CAST(printf('%016llx',random_id)||value "
			"AS BLOB) FROM deferred_inbound";
	}
	if (hasSearch) {
		sql += " UNION ALL SELECT chat,11,id,CAST(msg AS BLOB)"
			" FROM search_rows"
			" UNION ALL SELECT 0,14,rowid,CAST(text AS BLOB)"
			" FROM search_fts";
	}
	auto statement = Prepare(handle, sql.constData());
	if (!statement) {
		return std::nullopt;
	}
	auto digest = Digest();
	while (true) {
		const auto step = tdesktop_sqlite3_step(statement.get());
		if (step == SQLITE_DONE) {
			return digest;
		} else if (step != SQLITE_ROW) {
			return std::nullopt;
		}
		FoldRow(
			key,
			digest,
			tdesktop_sqlite3_column_int64(statement.get(), 0),
			tdesktop_sqlite3_column_int64(statement.get(), 1),
			tdesktop_sqlite3_column_int64(statement.get(), 2),
			tdesktop_sqlite3_column_blob(statement.get(), 3),
			tdesktop_sqlite3_column_bytes(statement.get(), 3));
	}
}

[[nodiscard]] bool StoreContent(
		tdesktop_sqlite3 *handle,
		const QByteArray &key,
		bool hasQueue,
		bool hasSearch) {
	const auto digest = ScanContent(handle, key, hasQueue, hasSearch);
	auto statement = Prepare(
		handle,
		"UPDATE witness.generation SET content=? WHERE id=1");
	return digest
		&& statement
		&& tdesktop_sqlite3_bind_blob(
			statement.get(),
			1,
			digest->data(),
			kDigestSize,
			SQLITE_TRANSIENT) == SQLITE_OK
		&& tdesktop_sqlite3_step(statement.get()) == SQLITE_DONE;
}

[[nodiscard]] bool ContentMatches(
		tdesktop_sqlite3 *handle,
		const QByteArray &key,
		bool hasQueue,
		bool hasSearch) {
	const auto digest = ScanContent(handle, key, hasQueue, hasSearch);
	auto statement = Prepare(
		handle,
		"SELECT content FROM witness.generation WHERE id=1"
		" AND typeof(content)='blob' AND length(content)=32");
	const auto match = digest
		&& statement
		&& tdesktop_sqlite3_step(statement.get()) == SQLITE_ROW
		&& CRYPTO_memcmp(
			tdesktop_sqlite3_column_blob(statement.get(), 0),
			digest->data(),
			kDigestSize) == 0;
	if (!match) {
		LOG(
			("SecretChats Error: the database content differs "
				"from its "
			"witness."));
	}
	return match;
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
			SQLITE_STATIC) == SQLITE_OK
		&& tdesktop_sqlite3_step(attach.get()) == SQLITE_DONE;
}

} // namespace

SecretChatDatabase::SecretChatDatabase(tdesktop_sqlite3 *handle)
: _handle(handle) {
}

SecretChatDatabase::~SecretChatDatabase() {
	tdesktop_sqlite3_close(_handle);
	SecretChats::WipeAndClear(_contentKey);
}

void SecretChatDatabase::DiscardOrphanWitness(const QString &path) {
	const auto file = QFileInfo(path);
	const auto directory = file.dir().canonicalPath();
	if (directory.isEmpty() || file.exists()) {
		return;
	}
	const auto witness = QDir(directory).filePath(file.fileName())
		+ QStringLiteral(".anchor");
	if (QFileInfo(witness).isSymLink()) {
		return;
	}
	for (const auto &name : {
		witness + QStringLiteral("-journal"),
		witness
	}) {
		if (QFile::exists(name) && !QFile::remove(name)) {
			return;
		}
	}
}

auto SecretChatDatabase::Open(
	const QString &path,
	const QByteArray &subkey,
		bool allowCreate,
		bool *unsupportedVersion)
-> std::unique_ptr<SecretChatDatabase> {
	if (unsupportedVersion) {
		*unsupportedVersion = false;
	}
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
		SQLITE_OPEN_READWRITE | (allowCreate ? SQLITE_OPEN_CREATE
			: 0) | SQLITE_OPEN_NOFOLLOW,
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
	result->_contentKey = DeriveContentKey(subkey);
	if (tdesktop_sqlite3_create_function_v2(
			handle,
			kFoldFunctionName,
			5,
			SQLITE_UTF8 | SQLITE_INNOCUOUS,
			&result->_contentKey,
			&FoldContent,
			nullptr,
			nullptr,
			nullptr) != SQLITE_OK) {
		return nullptr;
	}
	if (!RegisterDeadlineFunction(handle) || !RegisterHeadFunction(handle)) {
		return nullptr;
	}
	const auto schema = Scalar(handle, "PRAGMA main.user_version");
	if ((schema >= 3 && schema <= 8)
		&& !QFile::exists(QString::fromUtf8(witness))) {
		LOG(
			("SecretChats Error: the database generation witness "
				"is missing."));
		return nullptr;
	}
	if ((schema < 3 || schema > 8) && !(schema == 0 && allowCreate)) {
		if (unsupportedVersion) {
			*unsupportedVersion = (schema > 0);
		}
		LOG(("SecretChats Error: could not open database schema %1 "
			"(SQLite %2).")
			.arg(schema)
			.arg(tdesktop_sqlite3_errcode(handle)));
		return nullptr;
	}
	if (!AttachWitness(handle, witness, subkey)) {
		LOG(("SecretChats Error: could not attach database "
			"generation witness for schema %1.")
			.arg(schema));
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
		"PRAGMA main.synchronous=EXTRA; PRAGMA "
		"witness.synchronous=EXTRA;"
			"PRAGMA temp_store=MEMORY;"
			"PRAGMA temp.auto_vacuum=INCREMENTAL;"
			"CREATE TEMP TABLE search_matches(id INTEGER PRIMARY KEY);"
			"CREATE TEMP TABLE search_hidden(id INTEGER PRIMARY KEY);"
			"PRAGMA fullfsync=ON; PRAGMA secure_delete=ON; "
			"PRAGMA "
				"trusted_schema=OFF;")
		|| Scalar(handle, "PRAGMA main.synchronous") != 3
		|| Scalar(handle, "PRAGMA witness.synchronous") != 3) {
		return nullptr;
	}
	const auto valid = [&](int version) {
		return Scalar(
			handle,
			"PRAGMA witness.user_version") == version
			&& GenerationsMatch(handle)
			&& ContentMatches(
				handle,
				result->_contentKey,
				version >= 6,
				version == 8)
			&& bool(
				Prepare(
				handle,
				"SELECT chat,kind,id,value FROM main.records "
				"LIMIT 0"))
			&& bool(
				Prepare(
				handle,
				"SELECT chat,msg FROM main.search_rows "
				"LIMIT 0"))
			&& Scalar(
				handle,
				"SELECT v FROM main.search_fts_config WHERE "
				"k='secure-delete'"
				) == 1
			&& bool(
				Prepare(
					handle,
					"SELECT rowid FROM main.search_fts "
					"LIMIT 0"))
			&& (version == 3
				|| bool(
					Prepare(
						handle,
						"SELECT id FROM main.records "
						"INDEXED BY history_deadlines"
						" WHERE kind=3 AND "
						"secret_chat_deadline(value)"
						">0 LIMIT 0")))
			&& (version < 5
				|| Scalar(
						handle,
					"SELECT count(*) FROM main.sqlite_master "
					"WHERE type='index' AND name IN ("
					"'history_head_ids','history_head_random',"
					"'history_head_inbox','history_head_dates',"
					"'history_head_ttl','history_head_uploads',"
					"'history_head_read')") == 7);
	};
	if (schema == 8) {
		if (!valid(8) || !InstallContentTriggers(handle, true)) {
			LOG(("SecretChats Error: database schema 8 validation or "
				"trigger installation failed."));
			return nullptr;
		}
		return result;
	}
	if (!Execute(handle, "BEGIN IMMEDIATE")) {
		return nullptr;
	}
	const auto current = Scalar(handle, "PRAGMA main.user_version");
	if (current == 8) {
		return valid(8)
			&& InstallContentTriggers(handle, true)
			&& Execute(handle, "COMMIT")
				? std::move(result)
				: nullptr;
	}
	if (current >= 3 && current <= 7) {
		const auto upgraded = valid(current)
			&& (current >= 4 || Execute(handle, kCreateDeadlineIndex))
			&& (current >= 5 || CreateHeadIndexes(handle))
			&& (current >= 6 || CreateInboundQueue(handle))
			&& (current >= 6 || MigrateInboundQueue(handle))
			&& StoreContent(handle, result->_contentKey, true, true)
			&& InstallContentTriggers(handle, true)
			&& Execute(
				handle,
				"PRAGMA main.user_version=8; "
				"PRAGMA witness.user_version=8;"
				"UPDATE main.generation SET stamp=randomblob(32) WHERE id=1;"
				"UPDATE witness.generation SET stamp=(SELECT "
				"stamp FROM main.generation WHERE id=1) WHERE id=1;")
			&& Execute(handle, "COMMIT");
		if (!upgraded) {
			LOG(("SecretChats Error: database upgrade from version %1 "
				"failed (SQLite %2).")
				.arg(current)
				.arg(tdesktop_sqlite3_errcode(handle)));
		}
		return upgraded ? std::move(result) : nullptr;
	}
	if (current != schema
		|| Scalar(
		handle,
		"SELECT count(*) FROM witness.sqlite_schema") != 0
		|| Scalar(
			handle,
			"SELECT count(*) FROM main.sqlite_schema") != 0) {
		return nullptr;
	}
	if (!Execute(
		handle,
		"CREATE TABLE records("
			"chat INTEGER NOT NULL,kind INTEGER NOT NULL,id "
			"INTEGER NOT NULL,"
			"value BLOB NOT NULL,PRIMARY KEY(chat,kind,id)) "
			"WITHOUT ROWID;"
			"CREATE INDEX session_chats ON records(chat) WHERE "
			"kind=1;"
			"CREATE TABLE search_rows(id INTEGER PRIMARY KEY "
				"AUTOINCREMENT,chat INTEGER NOT NULL,"
			"msg INTEGER NOT NULL,UNIQUE(chat,msg));"
			"CREATE VIRTUAL TABLE search_fts USING "
				"fts5(text,tokenize='trigram case_sensitive "
				"1');"
			"INSERT INTO search_fts(search_fts,rank) "
				"VALUES('secure-delete',1);")) {
		return nullptr;
	}
	const auto initialized = Execute(
		handle,
		"CREATE TABLE main.generation(id INTEGER PRIMARY KEY "
			"CHECK(id=1),stamp BLOB NOT NULL);"
		"CREATE TABLE witness.generation(id INTEGER PRIMARY KEY "
			"CHECK(id=1),stamp BLOB NOT NULL,"
		"content BLOB NOT NULL);"
		"INSERT INTO main.generation VALUES(1,randomblob(32));"
		"INSERT INTO witness.generation SELECT id,stamp,zeroblob(32) "
			"FROM main.generation;"
		"PRAGMA main.user_version=8; "
				"PRAGMA witness.user_version=8;")
		&& CreateInboundQueue(handle)
		&& StoreContent(handle, result->_contentKey, true, true)
		&& Execute(handle, kCreateDeadlineIndex)
		&& CreateHeadIndexes(handle)
		&& valid(8)
		&& InstallContentTriggers(handle, true)
		&& Execute(handle, "COMMIT");
	return initialized ? std::move(result) : nullptr;
}

bool SecretChatDatabase::retryableError() const {
	const auto code = tdesktop_sqlite3_extended_errcode(_handle);
	if (code == SQLITE_IOERR_DATA || code == SQLITE_IOERR_CORRUPTFS) {
		return false;
	}
	switch (code & 0xFF) {
	case SQLITE_BUSY:
	case SQLITE_LOCKED:
	case SQLITE_READONLY:
	case SQLITE_FULL:
	case SQLITE_IOERR:
	case SQLITE_CANTOPEN:
	case SQLITE_PERM:
	case SQLITE_NOMEM:
	case SQLITE_INTERRUPT:
	case SQLITE_PROTOCOL: return true;
	}
	return false;
}

bool SecretChatDatabase::transaction(
		const std::function<bool()> &operation,
		bool *retryable) {
	const auto result = [&](bool ok) {
		if (!ok && retryable) {
			*retryable = retryableError();
		}
		return ok;
	};
	if (_inTransaction) {
		if (_rollback || tdesktop_sqlite3_get_autocommit(_handle)) {
			return result(false);
		}
		const auto ok = operation();
		_rollback = _rollback
			|| !ok
			|| tdesktop_sqlite3_get_autocommit(_handle);
		return result(!_rollback);
	}
	if (!Execute(_handle, "BEGIN IMMEDIATE")) {
		return result(false);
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
		return result(false);
	}
	if (tdesktop_sqlite3_total_changes64(_handle) != before
		&& !Execute(
			_handle,
			"UPDATE main.generation SET stamp=randomblob(32) "
			"WHERE id=1;"
			"UPDATE witness.generation SET stamp=(SELECT stamp "
			"FROM "
				"main.generation WHERE id=1) WHERE id=1;")) {
		return result(false);
	}
	return result(Execute(_handle, "COMMIT"));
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
			SQLITE_STATIC) == SQLITE_OK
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
	return transaction([&] {
		return clearDeferredInbound(chat)
			&& eraseIndexedMessages(chat)
			&& statement
			&& tdesktop_sqlite3_bind_int64(
				statement.get(),
				1,
				chat) == SQLITE_OK
			&& write(statement.get());
	});
}

bool SecretChatDatabase::indexMessage(
		quint64 chat,
		qint64 id,
		const QString &folded) {
	if (folded.isEmpty()) {
		return eraseIndexedMessages(chat, id);
	}
	auto text = folded.toUtf8();
	const auto wipe = gsl::finally([&] { SecretChats::WipeAndClear(text); });
	return transaction(
		[&] {
		auto existing = Prepare(
			_handle,
			"SELECT r.id,f.text FROM search_rows r "
			"LEFT JOIN search_fts f ON f.rowid=r.id "
			"WHERE r.chat=?1 AND r.msg=?2");
		if (!existing
			|| tdesktop_sqlite3_bind_int64(
				existing.get(),
				1,
				chat) != SQLITE_OK
			|| tdesktop_sqlite3_bind_int64(
				existing.get(),
				2,
				id) != SQLITE_OK) {
			return false;
		}
		auto rowid = qint64(0);
		auto oldText = QByteArray();
		auto hasOld = false;
		const auto existingStep = tdesktop_sqlite3_step(existing.get());
		if (existingStep == SQLITE_ROW) {
			rowid = tdesktop_sqlite3_column_int64(existing.get(), 0);
			hasOld = tdesktop_sqlite3_column_type(
				existing.get(),
				1) != SQLITE_NULL;
			if (hasOld) {
				oldText = Blob(existing, 1);
			}
			if (tdesktop_sqlite3_step(existing.get())
				!= SQLITE_DONE) {
				return false;
			}
		} else if (existingStep != SQLITE_DONE) {
			return false;
		}
		auto map = Prepare(
			_handle,
			"INSERT INTO search_rows(chat,msg) VALUES(?1,?2)"
			" ON CONFLICT(chat,msg) DO NOTHING");
		auto index = Prepare(
			_handle,
			"INSERT OR REPLACE INTO search_fts(rowid,text)"
			" SELECT id,?3 FROM search_rows "
			"WHERE chat=?1 AND msg=?2");
		const auto bind = [&](const Statement &statement) {
			return statement
				&& tdesktop_sqlite3_bind_int64(
					statement.get(),
					1,
					chat) == SQLITE_OK
				&& tdesktop_sqlite3_bind_int64(
					statement.get(),
					2,
					id) == SQLITE_OK;
		};
		if (!bind(map)
			|| !bind(index)
			|| tdesktop_sqlite3_bind_text(
				index.get(),
				3,
				text.constData(),
				text.size(),
				SQLITE_STATIC) != SQLITE_OK
			|| !write(map.get())
			|| !write(index.get())) {
			return false;
		}
		if (!rowid) {
			auto lookup = Prepare(
				_handle,
				"SELECT id FROM search_rows "
				"WHERE chat=?1 AND msg=?2");
			if (!lookup
				|| tdesktop_sqlite3_bind_int64(
					lookup.get(),
					1,
					chat) != SQLITE_OK
				|| tdesktop_sqlite3_bind_int64(
					lookup.get(),
					2,
					id) != SQLITE_OK
				|| tdesktop_sqlite3_step(lookup.get())
					!= SQLITE_ROW) {
				return false;
			}
			rowid = tdesktop_sqlite3_column_int64(lookup.get(), 0);
		}
		const auto foldedOld = !hasOld
			|| FoldSearchText(_handle, rowid, oldText);
		SecretChats::WipeAndClear(oldText);
		return foldedOld && FoldSearchText(_handle, rowid, text);
	});
}

bool SecretChatDatabase::eraseIndexedMessages(
		quint64 chat,
		std::optional<qint64> id) {
	return transaction(
		[&] {
		auto entries = Prepare(
			_handle,
			id
			? "SELECT r.id,f.text FROM search_rows r "
				"JOIN search_fts f ON f.rowid=r.id "
				"WHERE r.chat=?1 AND r.msg=?2"
			: "SELECT r.id,f.text FROM search_rows r "
				"JOIN search_fts f ON f.rowid=r.id "
				"WHERE r.chat=?1");
		if (!entries
			|| tdesktop_sqlite3_bind_int64(
				entries.get(),
				1,
				chat) != SQLITE_OK
			|| (id
				&& tdesktop_sqlite3_bind_int64(
					entries.get(),
					2,
					*id) != SQLITE_OK)) {
			return false;
		}
		while (true) {
			const auto step = tdesktop_sqlite3_step(entries.get());
			if (step == SQLITE_DONE) {
				break;
			} else if (step != SQLITE_ROW) {
				return false;
			}
			auto text = Blob(entries, 1);
			const auto folded = FoldSearchText(
				_handle,
				tdesktop_sqlite3_column_int64(entries.get(), 0),
				text);
			SecretChats::WipeAndClear(text);
			if (!folded) {
				return false;
			}
		}
		auto index = Prepare(
			_handle,
			id
			? "DELETE FROM search_fts WHERE rowid IN"
				" (SELECT id FROM search_rows "
				"WHERE chat=?1 AND msg=?2)"
			: "DELETE FROM search_fts WHERE rowid IN"
				" (SELECT id FROM search_rows "
				"WHERE chat=?1)");
		auto map = Prepare(
			_handle,
			id
			? "DELETE FROM search_rows WHERE chat=?1 AND msg=?2"
			: "DELETE FROM search_rows WHERE chat=?1");
		const auto bind = [&](const Statement &statement) {
			return statement
				&& tdesktop_sqlite3_bind_int64(
					statement.get(),
					1,
					chat) == SQLITE_OK
				&& (!id
					|| tdesktop_sqlite3_bind_int64(
					statement.get(),
					2,
					*id) == SQLITE_OK);
		};
		return bind(index)
			&& bind(map)
			&& write(index.get())
			&& write(map.get());
	});
}

bool SecretChatDatabase::collectSearchMatches(
		quint64 chat,
		const QString &folded) {
	auto text = folded.toUtf8();
	const auto indexed = !text.contains(char(0))
		&& (std::count_if(
		text.cbegin(),
		text.cend(),
		[](unsigned char ch) { return (ch & 0xC0) != 0x80; }) >= 3);
	auto phrase = QByteArray();
	const auto wipe = gsl::finally([&] {
		SecretChats::WipeAndClear(text);
		SecretChats::WipeAndClear(phrase);
	});
	auto statement = Prepare(
		_handle,
		indexed
		? "INSERT INTO search_matches SELECT r.msg FROM search_fts "
			"CROSS JOIN search_rows r ON "
			"r.id=search_fts.rowid"
			" WHERE search_fts MATCH ?3 AND r.chat=?1 AND "
				"instr(search_fts.text,?2)>0"
		: "INSERT INTO search_matches SELECT r.msg FROM search_rows r "
			"CROSS JOIN search_fts ON "
			"search_fts.rowid=r.id"
			" WHERE r.chat=?1 AND instr(search_fts.text,?2)>0");
	if (!statement
		|| tdesktop_sqlite3_bind_int64(
			statement.get(),
			1,
			chat) != SQLITE_OK
		|| tdesktop_sqlite3_bind_text(
			statement.get(),
			2,
			text.constData(),
			text.size(),
			SQLITE_STATIC) != SQLITE_OK) {
		return false;
	}
	if (indexed) {
		phrase.reserve(2 + text.size() + text.count('"'));
		phrase.append('"');
		for (auto ch : text) {
			phrase.append(ch);
			if (ch == '"') {
				phrase.append(ch);
			}
		}
		phrase.append('"');
		if (tdesktop_sqlite3_bind_text(
			statement.get(),
			3,
				phrase.constData(),
			phrase.size(),
					SQLITE_STATIC) != SQLITE_OK) {
			return false;
		}
	}
	return tdesktop_sqlite3_step(statement.get()) == SQLITE_DONE;
}

void SecretChatDatabase::releaseSearch(const void *searchOwner) {
	if (_searchOwner != searchOwner) {
		return;
	}
	_searchOwner = nullptr;
	_searchQuery.reset();
	_searchChat = 0;
	_searchGeneration.clear();
	(void)Execute(
		_handle,
		"DELETE FROM search_matches; DELETE FROM search_hidden;"
		"PRAGMA temp.incremental_vacuum;");
}

auto SecretChatDatabase::searchMessages(
		quint64 chat,
		const std::shared_ptr<const QString> &query,
		qint64 below,
		int limit,
		qint32 now,
		std::span<const qint64> hidden,
		const void *searchOwner)
-> std::optional<SearchPage> {
	if (!query || query->isEmpty() || limit <= 0) {
		return SearchPage();
	}
	auto snapshot = Prepare(
		_handle,
		"SELECT stamp FROM main.generation WHERE id=1");
	if (!snapshot || tdesktop_sqlite3_step(snapshot.get()) != SQLITE_ROW) {
		return std::nullopt;
	}
	const auto generation = Blob(snapshot, 0);
	_searchOwner = searchOwner;
	if (_searchQuery.lock() != query
		|| _searchChat != chat
		|| _searchGeneration != generation
		|| _inTransaction) {
		_searchQuery.reset();
		if (!Execute(_handle, "DELETE FROM search_matches")
			|| !collectSearchMatches(chat, *query)) {
			return std::nullopt;
		}
		if (!_inTransaction) {
			_searchQuery = query;
			_searchChat = chat;
			_searchGeneration = generation;
		}
	}
	if (!Execute(_handle, "DELETE FROM search_hidden")) {
		return std::nullopt;
	}
	auto expired = Prepare(
		_handle,
		"INSERT INTO search_hidden SELECT id FROM records "
		"INDEXED BY history_deadlines "
		"WHERE chat=?1 AND kind=3 AND secret_chat_deadline(value)>0 "
		"AND secret_chat_deadline(value)<=?2");
	if (!expired
		|| tdesktop_sqlite3_bind_int64(expired.get(), 1, chat) != SQLITE_OK
		|| tdesktop_sqlite3_bind_int(expired.get(), 2, now) != SQLITE_OK
		|| tdesktop_sqlite3_step(expired.get()) != SQLITE_DONE) {
		return std::nullopt;
	}
	auto hide = Prepare(
		_handle,
		"INSERT OR IGNORE INTO search_hidden VALUES(?)");
	for (const auto id : hidden) {
		if (!hide
			|| tdesktop_sqlite3_bind_int64(hide.get(), 1, id) != SQLITE_OK
			|| tdesktop_sqlite3_step(hide.get()) != SQLITE_DONE
			|| tdesktop_sqlite3_reset(hide.get()) != SQLITE_OK) {
			return std::nullopt;
		}
	}
	auto result = SearchPage();
	result.total = Scalar(
		_handle,
		"SELECT (SELECT count(*) FROM search_matches) - "
		"(SELECT count(*) FROM search_hidden h "
		"CROSS JOIN search_matches m ON m.id=h.id)");
	auto page = Prepare(
		_handle,
		"SELECT id FROM search_matches WHERE id<=?1 AND id NOT IN "
		"(SELECT id FROM search_hidden) ORDER BY id DESC LIMIT ?2");
	const auto last = below
		? std::max(below, qint64(0)) - 1
		: std::numeric_limits<qint64>::max();
	if (result.total < 0
		|| !page
		|| tdesktop_sqlite3_bind_int64(page.get(), 1, last) != SQLITE_OK
		|| tdesktop_sqlite3_bind_int(page.get(), 2, limit) != SQLITE_OK) {
		return std::nullopt;
	}
	while (true) {
		const auto step = tdesktop_sqlite3_step(page.get());
		if (step == SQLITE_DONE) {
			return result;
		} else if (step != SQLITE_ROW) {
			return std::nullopt;
		}
		result.ids.push_back(tdesktop_sqlite3_column_int64(page.get(), 0));
	}
}

auto SecretChatDatabase::nextDeadline(quint64 chat, qint32 after) const
-> std::optional<qint32> {
	const auto statement = Prepare(
		_handle,
		"SELECT secret_chat_deadline(value) FROM records INDEXED BY "
			"history_deadlines"
		" WHERE chat=?1 AND kind=3 "
		"AND secret_chat_deadline(value)>0"
		" AND secret_chat_deadline(value)>?2 ORDER BY "
			"secret_chat_deadline(value),id LIMIT 1");
	if (!statement
		|| tdesktop_sqlite3_bind_int64(
			statement.get(),
			1,
			chat) != SQLITE_OK
		|| tdesktop_sqlite3_bind_int(
			statement.get(),
			2,
			after) != SQLITE_OK) {
		return std::nullopt;
	}
	const auto step = tdesktop_sqlite3_step(statement.get());
	if (step == SQLITE_ROW) {
		return tdesktop_sqlite3_column_int(statement.get(), 0);
	}
	return (step == SQLITE_DONE)
		? std::make_optional(qint32(0))
		: std::nullopt;
}

auto SecretChatDatabase::expiredMessageIds(quint64 chat, qint32 now) const
-> std::optional<std::vector<qint64>> {
	const auto statement = Prepare(
		_handle,
		"SELECT id FROM records INDEXED BY history_deadlines"
		" WHERE chat=?1 AND kind=3 "
		"AND secret_chat_deadline(value)>0"
		" AND secret_chat_deadline(value)<=?2");
	if (!statement
		|| tdesktop_sqlite3_bind_int64(
			statement.get(),
			1,
			chat) != SQLITE_OK
		|| tdesktop_sqlite3_bind_int(
			statement.get(),
			2,
			now) != SQLITE_OK) {
		return std::nullopt;
	}
	auto result = std::vector<qint64>();
	while (true) {
		const auto step = tdesktop_sqlite3_step(statement.get());
		if (step == SQLITE_DONE) {
			return result;
		} else if (step != SQLITE_ROW) {
			return std::nullopt;
		}
		result.push_back(tdesktop_sqlite3_column_int64(statement.get(), 0));
	}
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

bool SecretChatDatabase::visitOutbox(
		quint64 chat,
		const std::function<bool(qint64, QByteArray, int)> &visit) const {
	auto rows = Prepare(
		_handle,
		"SELECT id,CASE WHEN length(value)>68 AND substr(value,25,4) "
		"IN (x'00000004',x'00000005',x'00000006',x'00000007') "
		"THEN CAST(substr(value,1,32) || "
		"substr(value,-36) AS BLOB) ELSE value END,length(value) "
		"FROM records WHERE chat=? AND kind=? ORDER BY id");
	if (!Bind(rows, chat, Collection::Outbox)) {
		return false;
	}
	while (true) {
		const auto step = tdesktop_sqlite3_step(rows.get());
		if (step == SQLITE_DONE) {
			return true;
		}
		if (step != SQLITE_ROW
			|| !visit(
				tdesktop_sqlite3_column_int64(rows.get(), 0),
				Blob(rows, 1),
				tdesktop_sqlite3_column_int(rows.get(), 2))) {
			return false;
		}
	}
}

auto SecretChatDatabase::list(quint64 chat, Collection kind, int limit) const
-> std::optional<std::vector<Record>> {
	auto statement = Prepare(
		_handle,
		"SELECT id,value FROM records WHERE chat=? AND kind=? ORDER "
		"BY "
			"id LIMIT ?");
	if (!Bind(statement, chat, kind)
		|| tdesktop_sqlite3_bind_int(
			statement.get(),
			3,
			limit) != SQLITE_OK) {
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

bool SecretChatDatabase::readPayloadPage(
		quint64 chat,
		std::span<const qint64> ids,
		const std::function<void(int, QByteArray, QByteArray)> &consume)
		const {
	constexpr auto kPageSize = 64;
	for (auto offset = 0; offset < int(ids.size()); offset += kPageSize) {
		const auto count = std::min(kPageSize, int(ids.size()) - offset);
		auto sql = QByteArray("WITH page(slot,id) AS (VALUES ");
		for (auto i = 0; i != count; ++i) {
			if (i) {
				sql += ',';
			}
			sql += '(' + QByteArray::number(i) + ",?)";
		}
		sql += ") SELECT page.slot,p.value,k.value FROM page"
			" CROSS JOIN records p ON p.chat=? AND p.kind=4 AND p.id=page.id"
			" CROSS JOIN records k ON k.chat=p.chat AND k.kind=5"
			" AND k.id=p.id";
		auto statement = Prepare(_handle, sql.constData());
		if (!statement
			|| tdesktop_sqlite3_bind_int64(
				statement.get(),
				count + 1,
				qint64(chat)) != SQLITE_OK) {
			return false;
		}
		for (auto i = 0; i != count; ++i) {
			if (tdesktop_sqlite3_bind_int64(
					statement.get(),
					i + 1,
					ids[offset + i]) != SQLITE_OK) {
				return false;
			}
		}
		auto step = tdesktop_sqlite3_step(statement.get());
		for (; step == SQLITE_ROW; step = tdesktop_sqlite3_step(
				statement.get())) {
			++_payloadRowsRead;
			consume(
				offset + tdesktop_sqlite3_column_int(statement.get(), 0),
				Blob(statement, 1),
				Blob(statement, 2));
		}
		if (step != SQLITE_DONE) {
			return false;
		}
	}
	return true;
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
		result.push_back(
			quint64(
				tdesktop_sqlite3_column_int64(
					statement.get(),
					0)));
	}
}

} // namespace Storage::details
