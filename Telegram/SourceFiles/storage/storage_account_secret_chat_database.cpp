#include "storage/storage_account_secret_chat_database.h"

#include "base/platform/base_platform_file_utilities.h"
#include "secret_chats/secret_chats_encryption.h"
#include "storage/details/storage_secret_chat_keystore.h"
#include "storage/details/storage_secret_chat_master.h"
#include "storage/storage_secret_chat_store.h"

#include <QtCore/QDataStream>
#include <QtCore/QDir>
#include <QtCore/QTemporaryDir>

namespace Storage {

using Store = SecretChatStore;
namespace {

using Collection = details::SecretChatDatabase::Collection;

} // namespace

details::SecretChatDatabase *Store::secretChatDatabase() {
	if (!_secretChatDatabase && ensureSecretChatMaster()) {
		const auto path = _basePath + u"secret-chats.db"_q;
		const auto established = _generation.has_value();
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
		if (_secretChatDatabase) {
			_generation = QByteArray("5");
			_existing = true;
		}
	}
	return _secretChatDatabase.get();
}

bool Store::resetIncompatibleSecretChats() {
	if ((!_secretChatDatabaseVersionUnsupported && !_secretChatResetAllowed)
		|| !_secretChatsIndexUnreadable) {
		return false;
	}
	retrySecretChatMaster();
	if (!_secretChatDatabaseVersionUnsupported && !_secretChatResetAllowed) {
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
		if (!details::RemoveSecretChatKeystoreElements(_basePath, elements)) {
			LOG(("SecretChats Warning: keystore cleanup incomplete."));
		}
		_generation.reset();
		_existing = false;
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

bool Store::retryableSecretChatReadError() const {
	return !_secretChatDatabaseVersionUnsupported
		&& (_secretChatDatabase
			? _secretChatDatabase->retryableError()
			: true);
}

SecretChatCommit Store::begin() {
	const auto db = secretChatDatabase();
	if (!db || _secretChatsIndexUnreadable || _secretChatChanges) {
		return { .retryable = retryableSecretChatReadError() };
	}
	auto result = SecretChatCommit();
	result.success = db->beginTransaction(&result.retryable);
	if (result.success) {
		_secretChatChanges.emplace();
	}
	return result;
}

void Store::backupIndex() {
	if (_secretChatChanges && !_previousIndex) {
		_previousIndex = index();
	}
}

void Store::backupDeletions() {
	if (_secretChatChanges && !_previousDeletions) {
		_previousDeletions = _secretChatDeletions;
	}
}

SecretChatCommit Store::finish(bool success) {
	Expects(_secretChatChanges.has_value());

	auto result = SecretChatCommit();
	result.success = _secretChatDatabase->finishTransaction(
		success,
		&result.retryable);
	if (result.success) {
		result.created = std::move(_secretChatChanges->created);
		if (_secretChatChanges->qts) {
			_secretChatsQts = *_secretChatChanges->qts;
		}
	} else {
		if (_previousIndex) {
			_secretChatsMap = std::move(_previousIndex->chats);
			_secretChatsTombstones = std::move(_previousIndex->tombstones);
			_secretChatsDhVerified = std::move(_previousIndex->dhVerified);
			_secretChatsQts = _previousIndex->qts;
		}
		for (const auto id : _secretChatChanges->created) {
			_secretChatsMap.remove(id);
		}
		if (_previousDeletions) {
			_secretChatDeletions = std::move(*_previousDeletions);
			_secretChatDeletions.uncertain = true;
		}
	}
	_previousIndex.reset();
	_previousDeletions.reset();
	_secretChatChanges.reset();
	result.qts = _secretChatsQts;
	return result;
}

bool Store::secretChatTransaction(const std::function<bool()> &operation) {
	if (_secretChatChanges) {
		return _secretChatDatabase->transaction(operation);
	}
	return begin().success && finish(operation()).success;
}

bool Store::writeSecretChatSession(
		SecretChatId id,
		QByteArray state,
		QByteArray keys) {
	const auto wipe = gsl::finally([&] {
		SecretChats::WipeAndClear(state);
		SecretChats::WipeAndClear(keys);
	});
	const auto db = secretChatDatabase();
	if (!db
		|| !id
		|| state.isEmpty()
		|| keys.isEmpty()
		|| _secretChatsIndexUnreadable) {
		return false;
	}
	const auto created = !_secretChatsMap.contains(id);
	if (created) {
		_secretChatsMap.try_emplace(id);
	}
	if (!db->transaction([&] {
		return db->put(id.bare, Collection::Session, 0, state)
			&& db->put(id.bare, Collection::Keys, 0, keys)
			&& (!created || prepareMediaCache(id));
	})) {
		if (created) {
			_secretChatsMap.remove(id);
		}
		return false;
	}
	if (_secretChatChanges && created) {
		_secretChatChanges->created.push_back(id);
	}
	return true;
}

auto Store::readSecretChatSession(SecretChatId id)
-> std::optional<std::pair<QByteArray, QByteArray>> {
	const auto db = secretChatDatabase();
	return db ? db->readSession(id.bare) : std::nullopt;
}

bool Store::writeSecretChatsIndex(int32 qts) {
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

int32 Store::currentSecretChatsQts() const {
	return (_secretChatChanges && _secretChatChanges->qts)
		? *_secretChatChanges->qts
		: _secretChatsQts;
}

bool Store::writeSecretChatsQts(int32 qts) {
	return (qts == currentSecretChatsQts()) || writeSecretChatsIndex(qts);
}

bool Store::currentSecretChatExists(SecretChatId id) const {
	return hasStoredSecretChat(id);
}

bool Store::hasStoredSecretChat(SecretChatId id) const {
	return _secretChatsMap.contains(id);
}

bool Store::enqueueDeferredSecretMessages(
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

auto Store::deferredSecretMessages(
		SecretChatId id,
		int limit,
		qint64 afterId)
-> std::optional<std::vector<details::SecretChatDatabase::Record>> {
	const auto db = secretChatDatabase();
	return db ? db->deferredInbound(id.bare, limit, afterId) : std::nullopt;
}

bool Store::removeDeferredSecretMessages(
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

bool Store::clearDeferredSecretMessages(SecretChatId id) {
	const auto db = secretChatDatabase();
	return db && db->clearDeferredInbound(id.bare);
}

bool Store::readSecretChats() {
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
	for (auto &[id, entry] : _secretChatsMap) {
		auto draft = db->get(id.bare, Collection::Draft, 0);
		auto cursor = db->get(id.bare, Collection::Draft, 1);
		if (!draft || !cursor) {
			return false;
		}
		entry.draft = std::move(*draft);
		entry.cursor = std::move(*cursor);
	}
	return _secretChatsMap.empty()
		|| db->transaction([&] {
		for (const auto &[id, entry] : _secretChatsMap) {
			if (!prepareMediaCache(id)) {
				return false;
			}
		}
		return true;
	});
}

} // namespace Storage
