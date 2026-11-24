#include "storage/details/storage_secret_chat_database_deadline.h"

#include "secret_chats/secret_chats_store.h"
#include "storage/details/storage_secret_chat_database.h"
#include "td_sqlcipher/sqlite3.h"

namespace Storage::details {
namespace {

void ReadDeadline(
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
	tdesktop_sqlite3_result_int(context, head->destroyAt);
}

} // namespace

bool RegisterDeadlineFunction(
		tdesktop_sqlite3 *handle) {
	return tdesktop_sqlite3_create_function_v2(
		handle,
		"secret_chat_deadline",
		1,
		SQLITE_UTF8 | SQLITE_DETERMINISTIC | SQLITE_INNOCUOUS,
		nullptr,
		&ReadDeadline,
		nullptr,
		nullptr,
		nullptr) == SQLITE_OK;
}

} // namespace Storage::details
