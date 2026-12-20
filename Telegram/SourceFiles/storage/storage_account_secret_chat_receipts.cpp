#include "storage/storage_account_secret_chat_receipts.h"

#include "secret_chats/secret_chats_store.h"
#include "storage/storage_account.h"
#include "storage/storage_secret_chat_context.h"

#include <QtCore/QDataStream>

namespace Storage {
namespace {

using SecretChats::Task;
using Store = SecretChatStore;
using Kind = details::SecretChatDatabase::Collection;
using Deadline = details::SecretChatPendingDeadline;

} // namespace

auto ReadPendingDeadline(
		not_null<details::SecretChatDatabase*> db,
		SecretChatId id,
		int64 msgId,
		uint64 randomId) -> std::optional<TimeId> {
	const auto data = db->get(id.bare, Kind::PendingDeadline, msgId);
	if (!data) {
		return std::nullopt;
	} else if (data->isEmpty()) {
		return TimeId();
	}
	auto stream = QDataStream(*data);
	stream.setVersion(QDataStream::Qt_5_1);
	auto stored = quint64();
	auto value = qint32();
	stream >> stored >> value;
	if (stream.status() != QDataStream::Ok
		|| !stream.atEnd()
		|| stored != randomId
		|| value <= 0) {
		return std::nullopt;
	}
	return value;
}

bool Store::deferDeadlines(
		SecretChatId id,
		const std::vector<Deadline> &pending) {
	Expects(_secretChatChanges.has_value());
	if (!id || !currentSecretChatExists(id)) {
		return false;
	}
	const auto db = _secretChatDatabase.get();
	for (const auto &[msgId, randomId, when] : pending) {
		const auto previous = ReadPendingDeadline(db, id, msgId, randomId);
		if (!previous || when <= 0 || secretChatRecordDenied(id, msgId)) {
			return false;
		} else if (*previous && *previous <= when) {
			continue;
		}
		auto bytes = QByteArray();
		auto out = QDataStream(&bytes, QIODevice::WriteOnly);
		out.setVersion(QDataStream::Qt_5_1);
		out << quint64(randomId) << qint32(when);
		if (out.status() != QDataStream::Ok
			|| !db->put(id.bare, Kind::PendingDeadline, msgId, bytes)) {
			return false;
		}
	}
	return true;
}

std::optional<TimeId> Store::applyDeferredDeadline(
		SecretChatId id,
		int64 msgId,
		uint64 randomId) {
	Expects(_secretChatChanges.has_value());
	if (!id || !currentSecretChatExists(id)) {
		return std::nullopt;
	}
	const auto db = _secretChatDatabase.get();
	const auto when = ReadPendingDeadline(db, id, msgId, randomId);
	if (!when || !*when) {
		return when;
	}
	if (!db->erase(id.bare, Kind::PendingDeadline, msgId)) {
		return std::nullopt;
	}
	const auto bytes = db->get(id.bare, Kind::Head, msgId);
	if (!bytes) {
		return std::nullopt;
	} else if (bytes->isEmpty() || secretChatRecordDenied(id, msgId)) {
		return TimeId();
	}
	auto record = SecretChats::DeserializeHead(*bytes);
	if (!record
		|| record->msgId != msgId
		|| record->randomId != randomId
		|| !record->out
		|| record->ttl <= 0) {
		return std::nullopt;
	}
	if (record->sendFailed
		|| (record->destroyAt && record->destroyAt <= *when)) {
		return TimeId();
	}
	record->destroyAt = *when;
	return writeSecretChatHead(id, msgId, SecretChats::SerializeHead(*record))
		? when
		: std::nullopt;
}

Task<bool> Account::deferSecretChatDeadlines(
		SecretChatId id,
		std::vector<Deadline> pending) {
	Expects(_secretChatTransaction);
	if (pending.empty()) {
		co_return true;
	}
	co_return co_await secretContext().call(
		&Store::deferDeadlines,
		id,
		std::move(pending));
}

Task<std::optional<TimeId>> Account::applyDeferredSecretChatDeadline(
		SecretChatId id,
		int64 msgId,
		uint64 randomId) {
	Expects(_secretChatTransaction);
	const auto result = co_await secretContext().call(
		&Store::applyDeferredDeadline,
		id,
		msgId,
		randomId);
	if (result && *result) {
		_pendingDeadlines.push_back({ id, msgId, *result });
	}
	co_return result;
}

} // namespace Storage
