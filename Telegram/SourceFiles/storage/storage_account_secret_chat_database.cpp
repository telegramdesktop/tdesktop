#include "storage/storage_account_secret_chat_database.h"

#include "base/platform/base_platform_file_utilities.h"
#include "secret_chats/secret_chats_encryption.h"
#include "storage/details/storage_secret_chat_keystore.h"
#include "storage/details/storage_secret_chat_master.h"
#include "storage/storage_account.h"

#include <QtCore/QDataStream>
#include <QtCore/QDir>
#include <QtCore/QTemporaryDir>

namespace Storage {
namespace {

using Collection = details::SecretChatDatabase::Collection;

} // namespace

details::SecretChatDatabase *Account::secretChatDatabase() {
	if (!_secretChatDatabase && ensureSecretChatMaster()) {
		const auto path = _basePath + u"secret-chats.db"_q;
		const auto generation = readPrefGeneric(
			"secret-chats-database");
		const auto established = generation.has_value();
		if (established && !QFile::exists(path)) {
			_secretChatDatabaseVersionUnsupported = true;
			return nullptr;
		}
		auto key = _secretChatMaster->subkey(
			"secret-chat-database-v1");
		_secretChatDatabase = details::SecretChatDatabase::Open(
			path,
			key,
			!established,
			&_secretChatDatabaseVersionUnsupported);
		SecretChats::WipeAndClear(key);
		if (_secretChatDatabase && generation != QByteArray("5")) {
			writePrefGeneric(
				"secret-chats-database",
				QByteArray("5"));
			writePrefs();
		}
	}
	return _secretChatDatabase.get();
}

bool Account::resetIncompatibleSecretChats() {
	if (!_secretChatDatabaseVersionUnsupported
		|| !_secretChatsIndexUnreadable) {
		return false;
	}
	retrySecretChatMaster();
	if (!_secretChatDatabaseVersionUnsupported) {
		return false;
	}
	_secretChatDatabase.reset();
	const auto name = u"secret-chats.db"_q;
	const auto live = _basePath + name;
	const auto removeAuxiliary = [&] {
		auto dir = QDir(_basePath);
		for (const auto &entry : dir.entryInfoList(
				{ u"scmedia_*"_q },
				QDir::Dirs | QDir::NoDotAndDotDot)) {
			if (entry.isSymLink()
				|| !QDir(entry.absoluteFilePath()).removeRecursively()) {
				return false;
			}
		}
		for (const auto &suffix : {
			u"-journal"_q, u"-wal"_q, u"-shm"_q,
			u".anchor-journal"_q, u".anchor-wal"_q, u".anchor-shm"_q }) {
			if (QFile::exists(live + suffix)
				&& !QFile::remove(live + suffix)) {
				return false;
			}
		}
		const auto files = dir.entryList(
			{ u"secret-chats.db-mj*"_q },
			QDir::Files);
		for (const auto &file : files) {
			if (dir.exists(file) && !dir.remove(file)) {
				return false;
			}
		}
		return true;
	};
	if (!_secretChatMaster) {
		const auto elements = details::ReadSecretChatKeystoreElements(
			_basePath);
		if (!removeAuxiliary()
			|| (QFile::exists(live) && !QFile::remove(live))
			|| (QFile::exists(live + u".anchor"_q)
				&& !QFile::remove(live + u".anchor"_q))
			|| !details::RemoveSecretChatMasterFiles(_basePath)) {
			return false;
		}
		details::RemoveSecretChatKeystoreElements(_basePath, elements);
		clearPref("secret-chats-database");
		writePrefs();
		_secretChatDeletions = {};
		retrySecretChatMaster();
		return !_secretChatsIndexUnreadable;
	}
	auto staging = QTemporaryDir(_basePath + u"sc-reset-XXXXXX"_q);
	if (!staging.isValid()) {
		return false;
	}
	const auto fresh = staging.filePath(name);
	auto key = _secretChatMaster->subkey("secret-chat-database-v1");
	const auto created = bool(
		details::SecretChatDatabase::Open(
			fresh,
			key,
			true));
	SecretChats::WipeAndClear(key);
	if (!created || !removeAuxiliary()) {
		return false;
	}
	if (!base::Platform::RenameWithOverwrite(
			fresh + u".anchor"_q,
			live + u".anchor"_q)
		|| !base::Platform::RenameWithOverwrite(fresh, live)) {
		return false;
	}
	_secretChatDeletions = {};
	retrySecretChatMaster();
	return !_secretChatsIndexUnreadable;
}

bool Account::retryableSecretChatReadError() const {
	return !_secretChatDatabaseVersionUnsupported
		&& (_secretChatDatabase
			? _secretChatDatabase->retryableError()
			: true);
}

bool Account::secretChatTransaction(
		const std::function<bool()> &operation,
		bool *retryable) {
	const auto db = secretChatDatabase();
	if (!db || _secretChatsIndexUnreadable) {
		if (retryable) {
			*retryable = retryableSecretChatReadError();
		}
		return false;
	}
	if (_secretChatChanges) {
		return db->transaction(operation, retryable);
	}
	auto changes = SecretChatChanges();
	_secretChatChanges = &changes;
	const auto reset = gsl::finally([&] { _secretChatChanges = nullptr; });
	if (!db->transaction(operation, retryable)) {
		return false;
	}
	for (const auto id : changes.created) {
		_secretChatsMap.try_emplace(id);
	}
	if (changes.qts) {
		_secretChatsQts = *changes.qts;
	}
	return true;
}

bool Account::writeSecretChatSession(
		SecretChatId id,
	const QByteArray &state,
	const QByteArray &keys) {
	const auto db = secretChatDatabase();
	if (!db
		|| !id
		|| state.isEmpty()
		|| keys.isEmpty()
		|| _secretChatsIndexUnreadable) {
		return false;
	}
	if (!db->transaction([&] {
		return db->put(id.bare, Collection::Session, 0, state)
			&& db->put(id.bare, Collection::Keys, 0, keys);
	})) {
		return false;
	}
	if (!_secretChatChanges) {
		_secretChatsMap.try_emplace(id);
	} else if (!currentSecretChatExists(id)) {
		_secretChatChanges->created.push_back(id);
	}
	return true;
}

auto Account::readSecretChatSession(SecretChatId id)
-> std::optional<std::pair<QByteArray, QByteArray>> {
	const auto db = secretChatDatabase();
	return db ? db->readSession(id.bare) : std::nullopt;
}

bool Account::writeSecretChatsIndex(int32 qts) {
	const auto db = secretChatDatabase();
	if (!db || _secretChatsIndexUnreadable) {
		return false;
	}
	auto bytes = QByteArray();
	auto stream = QDataStream(&bytes, QIODevice::WriteOnly);
	stream.setVersion(QDataStream::Qt_5_1);
	stream << qint32(qts) << _secretChatsDhVerified
		<< quint32(_secretChatsTombstones.size());
	for (const auto &[raw, history] : _secretChatsTombstones) {
		stream << qint32(raw) << history;
	}
	if (stream.status() != QDataStream::Ok
		|| !db->put(0, Collection::Account, 1, bytes)) {
		return false;
	}
	if (_secretChatChanges) {
		_secretChatChanges->qts = qts;
	} else {
		_secretChatsQts = qts;
	}
	return true;
}

bool Account::commitSecretChatInbound(
		std::optional<int32> qts,
		const std::function<bool()> &write) {
	if (!qts) {
		return secretChatTransaction(write);
	}
	return secretChatTransaction([&] {
		return write() && writeSecretChatsIndex(*qts);
	});
}

int32 Account::currentSecretChatsQts() const {
	return (_secretChatChanges && _secretChatChanges->qts)
		? *_secretChatChanges->qts
		: _secretChatsQts;
}

bool Account::writeSecretChatsQts(int32 qts) {
	return (qts == currentSecretChatsQts()) || writeSecretChatsIndex(qts);
}

bool Account::currentSecretChatExists(SecretChatId id) const {
	return hasStoredSecretChat(id)
		|| (_secretChatChanges
			&& ranges::contains(_secretChatChanges->created, id));
}

bool Account::hasStoredSecretChat(SecretChatId id) const {
	return _secretChatsMap.contains(id);
}

bool Account::enqueueDeferredSecretMessages(
		const std::vector<DeferredSecretMessage> &messages,
		std::optional<int32> qts) {
	const auto db = secretChatDatabase();
	if (!db || _secretChatsIndexUnreadable) {
		return false;
	}
	return secretChatTransaction([&] {
		for (const auto &message : messages) {
			if (!db->enqueueDeferredInbound(
					message.chatId.bare,
				message.randomId,
				message.data)) {
				return false;
			}
		}
		return !qts || writeSecretChatsIndex(*qts);
	});
}

auto Account::deferredSecretMessages(
		SecretChatId id,
		int limit,
		qint64 afterId)
-> std::optional<std::vector<details::SecretChatDatabase::Record>> {
	const auto db = secretChatDatabase();
	return db ? db->deferredInbound(id.bare, limit, afterId) : std::nullopt;
}

bool Account::removeDeferredSecretMessages(
		SecretChatId id,
		const std::vector<std::pair<int64, uint64>> &rows) {
	const auto db = secretChatDatabase();
	return db
		&& db->transaction([&] {
		for (const auto &row : rows) {
			if (!db->removeDeferredInbound(id.bare, row.first, row.second)) {
				return false;
			}
		}
		return true;
	});
}

bool Account::clearDeferredSecretMessages(SecretChatId id) {
	const auto db = secretChatDatabase();
	return db && db->clearDeferredInbound(id.bare);
}

bool Account::readSecretChats() {
	const auto db = secretChatDatabase();
	if (!db) {
		LOG(("SecretChats Error: could not open database while loading "
			"the chat index."));
		return false;
	}
	const auto chats = db->chats();
	const auto settings = db->get(0, Collection::Account, 1);
	if (!chats || !settings) {
		LOG(("SecretChats Error: could not read chat index records."));
		return false;
	}
	auto qts = qint32(-1);
	auto dh = QByteArray();
	auto tombstones = base::flat_map<int32, bool>();
	if (!settings->isEmpty()) {
		auto stream = QDataStream(*settings);
		stream.setVersion(QDataStream::Qt_5_1);
		auto count = quint32();
		stream >> qts >> dh >> count;
		if (count > quint64(settings->size()) / 5) {
			_secretChatDatabaseVersionUnsupported = true;
			return false;
		}
		for (auto i = quint32(); i < count; ++i) {
			auto raw = qint32();
			auto history = false;
			stream >> raw >> history;
			tombstones.emplace(raw, history);
		}
		if (stream.status() != QDataStream::Ok || !stream.atEnd()) {
			_secretChatDatabaseVersionUnsupported = true;
			return false;
		}
	}
	auto map = base::flat_map<SecretChatId, SecretChatStorage>();
	for (const auto id : *chats) {
		const auto cache = db->get(id, Collection::Account, 1);
		if (!cache) {
			return false;
		}
		auto valid = false;
		const auto key = cache->toULongLong(&valid);
		if (!cache->isEmpty() && !valid) {
			_secretChatDatabaseVersionUnsupported = true;
			return false;
		}
		map.emplace(
			SecretChatId{ id },
			SecretChatStorage{ .mediaCache = key });
	}
	_secretChatsMap = std::move(map);
	_secretChatsDhVerified = std::move(dh);
	_secretChatsTombstones = std::move(tombstones);
	_secretChatsQts = qts;
	return migrateSecretDrafts();
}

} // namespace Storage
