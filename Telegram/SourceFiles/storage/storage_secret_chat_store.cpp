#include "storage/storage_secret_chat_store.h"

#include "base/openssl_help.h"
#include "mtproto/mtproto_auth_key.h"
#include "secret_chats/secret_chats_encryption.h"
#include "storage/details/storage_file_utilities.h"
#include "storage/details/storage_secret_chat_file.h"
#include "storage/details/storage_secret_chat_master_file.h"
#include "storage/storage_secret_chat_cache_files.h"

#include <QtCore/QDir>

namespace Storage {

using Store = SecretChatStore;
namespace {

using namespace details;
using Collection = details::SecretChatDatabase::Collection;

[[nodiscard]] bool SafeFolder(const QString &path) {
	const auto info = QFileInfo(QDir(path).absolutePath());
	return info.isDir() && !info.isSymLink() && info.isReadable();
}

[[nodiscard]] QByteArray ReadAnchor(const QString &path) {
	const auto anchor = QFileInfo(path + u"scmkg"_q);
	if (!SafeFolder(path) || !anchor.isFile() || anchor.isSymLink()) {
		return {};
	}
	const auto bytes = SecretChatMasterFile::ReadMasterBytes(
		anchor.absoluteFilePath());
	return (bytes.size() == 32) ? bytes : QByteArray();
}

[[nodiscard]] QString SecretChatMediaCacheFolder() {
	return u"scmedia_"_q;
}

void SweepSecretMediaCaches(
		const QString &base,
		const base::flat_set<FileKey> &alive) {
	auto good = base::flat_set<QString>();
	good.reserve(alive.size());
	for (const auto key : alive) {
		good.emplace(SecretChatMediaCacheFolder() + ToFilePart(key));
	}
	const auto entries = QDir(base).entryInfoList(
		QDir::Dirs | QDir::NoDotAndDotDot);
	for (const auto &entry : entries) {
		const auto name = entry.fileName();
		if (name.startsWith(SecretChatMediaCacheFolder())
			&& !entry.isSymLink()
			&& !good.contains(name)) {
			QDir(entry.absoluteFilePath()).removeRecursively();
		}
	}
}

} // namespace

SecretChatStorage::~SecretChatStorage() {
	for (const auto bytes : { &key, &draft, &cursor }) {
		if (bytes->isDetached()) {
			SecretChats::WipeAndClear(*bytes);
		}
	}
}

SecretChatStore::~SecretChatStore() = default;

SecretChatStorage Store::chatInfo(SecretChatId id) const {
	const auto i = _secretChatsMap.find(id);
	return (i == _secretChatsMap.end()) ? SecretChatStorage() : i->second;
}

bool Store::checkLogoutMarker() {
	Expects(_secretChatWriterLock != nullptr);

	const auto marker = QFileInfo(_basePath + u"secret-chats.db.logout"_q);
	if (!marker.exists() && !marker.isSymLink()) {
		return true;
	}
	auto readError = true;
	const auto expected = marker.isFile() && !marker.isSymLink()
		? SecretChatMasterFile::ReadMasterBytes(
			marker.absoluteFilePath(),
			&readError)
		: QByteArray();
	const auto current = ReadAnchor(_basePath);
	if (expected.size() == 32 && !current.isEmpty() && expected != current) {
		return true;
	}
	if (expected.size() == 32
		&& (expected == current
			|| (current.isEmpty()
				&& !QFile::exists(_basePath + u"scmk"_q)
				&& !QFile::exists(_basePath + u"scmkb"_q)))) {
		_logoutAnchor = expected;
		const auto erased = eraseLocked();
		_logoutAnchor.reset();
		if (erased) {
			return true;
		}
		_interruptedLogout = SecretChatInterruptedLogout{
			.anchor = expected,
			.automatic = true,
		};
		_secretChatsIndexUnreadable = _existing = true;
		_secretChatResetAllowed = true;
		return false;
	}
	auto anchor = (expected.size() == 32)
		? expected
		: readError ? QByteArray() : current;
	_secretChatsIndexUnreadable = _existing = true;
	if (!anchor.isEmpty()) {
		_secretChatDatabaseVersionUnsupported = true;
		_interruptedLogout = SecretChatInterruptedLogout{
			.anchor = std::move(anchor),
			.automatic = false,
		};
	}
	return false;
}

void Store::markInterruptedLogout() {
	if (!_logoutAnchor
		|| _logoutAnchor->isEmpty()
		|| *_logoutAnchor != ReadAnchor(_basePath)) {
		return;
	}
	const auto path = _basePath + u"secret-chats.db.logout"_q;
	const auto marker = QFileInfo(path);
	if (marker.isSymLink() || (marker.exists() && !marker.isFile())) {
		return;
	}
	if (marker.exists()) {
		const auto previous = SecretChatMasterFile::ReadMasterBytes(path);
		if (!_secretChatWriterLock || previous == *_logoutAnchor) {
			return;
		}
	}
	if (!SecretChatMasterFile::WriteMasterFile(path, *_logoutAnchor)) {
		LOG(("SecretChats Error: logout marker not persisted."));
	}
}

QByteArray Store::logoutAnchor() const {
	return _logoutAnchor.value_or(QByteArray());
}

Store::EraseResult Store::logout(
		const QString &path,
		std::optional<QByteArray> expected) {
	if ((!_basePath.isEmpty() && _basePath != path)
		|| path.isEmpty()
		|| !path.endsWith('/')) {
		return EraseResult::Failed;
	}
	if (expected && _logoutAnchor && expected != _logoutAnchor) {
		return EraseResult::Failed;
	}
	const auto unowned = !_basePath.isEmpty()
		&& !_secretChatWriterLock
		&& !_logoutAnchor
		&& !expected;
	_basePath = path;
	if (expected) {
		_logoutAnchor = std::move(expected);
	}
	_secretChatDatabase.reset();
	_secretChatMaster.reset();
	_localKey.reset();
	const auto folder = QFileInfo(QDir(path).absolutePath());
	if (!folder.exists()
		&& !folder.isSymLink()
		&& !_logoutAnchor
		&& !_secretChatWriterLock) {
		return EraseResult::Done;
	}
	if (!SafeFolder(path)
		|| QFileInfo(path + u"secret-chats.db.lock"_q).isSymLink()) {
		return EraseResult::Failed;
	}
	if (!_secretChatWriterLock) {
		if (!_logoutAnchor && !unowned) {
			if (const auto anchor = ReadAnchor(path); !anchor.isEmpty()) {
				_logoutAnchor = anchor;
			}
		}
		_secretChatWriterLock = LockSecretChatStore(path);
		if (!_secretChatWriterLock) {
			return (_logoutAnchor && !_logoutAnchor->isEmpty())
				? EraseResult::Busy
				: EraseResult::Failed;
		}
		if (unowned
			&& (hasSecretChatDatabase() || !ReadAnchor(path).isEmpty())) {
			return EraseResult::Failed;
		}
	}
	const auto current = ReadAnchor(path);
	if (_logoutAnchor
		&& (_logoutAnchor->isEmpty()
			|| *_logoutAnchor != current)) {
		const auto marker = QFileInfo(path + u"secret-chats.db.logout"_q);
		if (!current.isEmpty()
			|| _logoutAnchor->isEmpty()
			|| QFile::exists(path + u"scmk"_q)
			|| QFile::exists(path + u"scmkb"_q)
			|| !marker.isFile()
			|| marker.isSymLink()
			|| *_logoutAnchor != SecretChatMasterFile::ReadMasterBytes(
				marker.absoluteFilePath())) {
			return EraseResult::Failed;
		}
	}
	if (!_logoutAnchor) {
		_logoutAnchor = current;
	}
	markInterruptedLogout();
	return eraseLocked() ? EraseResult::Done : EraseResult::Failed;
}

SecretChatOpening Store::open(SecretChatProfile profile) {
	close();
	_basePath = std::move(profile.path);
	_localKey = std::move(profile.key);
	_generation = std::move(profile.generation);
	const auto discarded = (!hasSecretChatDatabase() || lockSecretChatStore())
		&& discardOrphanSecretChatWitness();
	_existing = hasSecretChatDatabase();
	_secretChatsIndexUnreadable = !discarded
		|| (_existing && (!readSecretChats() || !loadSecretChatDeletions()));
	if (_existing && !_secretChatsIndexUnreadable) {
		auto alive = base::flat_set<FileKey>();
		for (const auto &[id, entry] : _secretChatsMap) {
			if (entry.mediaCache) {
				alive.emplace(entry.mediaCache);
			}
		}
		SweepSecretMediaCaches(_basePath, alive);
	}
	return opening();
}

SecretChatIndex Store::index() const {
	return {
		.chats = _secretChatsMap,
		.tombstones = _secretChatsTombstones,
		.dhVerified = _secretChatsDhVerified,
		.qts = _secretChatsQts,
	};
}

SecretChatDeletionState Store::deletions() const {
	auto result = _secretChatDeletions;
	result.hidden.clear();
	for (const auto &op : result.operations) {
		auto &ids = result.hidden[op.request.chatId];
		for (const auto &target : op.request.targets) {
			ids.push_back(target.msgId);
		}
	}
	for (auto &[id, ids] : result.hidden) {
		ranges::sort(ids);
	}
	return result;
}

SecretChatOpening Store::opening() {
	return {
		.index = index(),
		.deletions = deletions(),
		.generation = _generation,
		.protection = (!_secretChatsIndexUnreadable && _secretChatMaster)
			? _secretChatMaster->mode()
			: SecretChatsProtection::Locked,
		.existing = _existing,
		.unreadable = _secretChatsIndexUnreadable,
		.incompatible = _secretChatDatabaseVersionUnsupported,
		.resetAllowed = _secretChatDatabaseVersionUnsupported
			|| _secretChatResetAllowed,
		.recovery = _interruptedLogout
			? (_secretChatDatabaseVersionUnsupported
				? SecretChatRecovery::InterruptedLogout
				: SecretChatRecovery::Automatic)
			: _secretChatDatabaseVersionUnsupported
			? SecretChatRecovery::Reset
			: !_secretChatsIndexUnreadable
			? SecretChatRecovery::None
			: _openingCancelled
			? SecretChatRecovery::Manual
			: SecretChatRecovery::Automatic,
		.interruptedLogout = _interruptedLogout,
	};
}

SecretChatOpening Store::unlock(SecretChatUnlock mode) {
	_silentOpening = (mode == SecretChatUnlock::Silent);
	const auto guard = gsl::finally([&] { _silentOpening = false; });
	if (mode == SecretChatUnlock::Reset) {
		if (!resetIncompatibleSecretChats()) {
			return opening();
		}
	} else if (_secretChatsIndexUnreadable) {
		retrySecretChatMaster();
	}
	_secretChatsIndexUnreadable = _secretChatsIndexUnreadable
		|| !secretChatDatabase()
		|| !loadSecretChatDeletions();
	return opening();
}

void Store::close() {
	_openingCancelled = false;
	_requireKeystore = false;
	_logoutAnchor.reset();
	_interruptedLogout.reset();
	_secretChatDatabase.reset();
	_secretChatMaster.reset();
	_secretChatWriterLock.reset();
	_localKey.reset();
	_secretChatChanges.reset();
	_previousIndex.reset();
	_previousDeletions.reset();
	_secretChatMasterTried = false;
	_secretChatDatabaseVersionUnsupported = false;
	_secretChatResetAllowed = false;
	_secretChatsIndexUnreadable = false;
	_secretChatsMap.clear();
	_secretChatsTombstones.clear();
	_secretChatsDhVerified.clear();
	_secretChatsQts = -1;
	_secretChatDeletions = {};
	_secretChatDeniedHidden.clear();
	_secretChatPendingHidden.clear();
	_generation.reset();
	_existing = false;
	_basePath.clear();
}

std::vector<SecretChatId> Store::secretChatsIds() const {
	auto result = std::vector<SecretChatId>();
	result.reserve(_secretChatsMap.size());
	for (const auto &[id, keys] : _secretChatsMap) {
		result.push_back(id);
	}
	return result;
}

bool Store::hasSecretChatDatabase() {
	const auto marker = QFileInfo(_basePath + u"secret-chats.db.logout"_q);
	return marker.exists()
		|| marker.isSymLink()
		|| _generation.has_value()
		|| QFile::exists(_basePath + u"secret-chats.db"_q)
		|| QFile::exists(_basePath + u"secret-chats.db.anchor"_q);
}

bool Store::lockSecretChatStore() {
	if (!_secretChatWriterLock && QDir().mkpath(_basePath)) {
		if (!_logoutAnchor) {
			_logoutAnchor = ReadAnchor(_basePath);
		}
		_secretChatWriterLock = details::LockSecretChatStore(_basePath);
		if (_secretChatWriterLock && _logoutAnchor->isEmpty()) {
			_logoutAnchor.reset();
		}
	}
	return _secretChatWriterLock && checkLogoutMarker();
}

bool Store::discardOrphanSecretChatWitness() {
	if (QFile::exists(_basePath + u"scmk"_q)
		|| QFile::exists(_basePath + u"scmkb"_q)) {
		return true;
	}
	if (!details::SecretChatDatabase::DiscardOrphanWitness(
		_basePath + u"secret-chats.db"_q)) {
		return false;
	}
	if (!QFile::exists(_basePath + u"secret-chats.db"_q)
		&& !QFile::exists(_basePath + u"secret-chats.db.anchor"_q)) {
		_generation.reset();
	}
	return true;
}

bool Store::ensureSecretChatMaster() {
	if (_secretChatMasterTried || !_localKey) {
		return _secretChatMaster != nullptr;
	}
	_secretChatMasterTried = true;
	_openingCancelled = false;
	if (!lockSecretChatStore() || !discardOrphanSecretChatWitness()) {
		return false;
	}
	constexpr char kInfo[] = "tprivate scmk local key v1";
	auto mac = openssl::HmacSha256(
		_localKey->data(),
		bytes::const_span(
			reinterpret_cast<const bytes::type*>(kInfo),
			sizeof(kInfo) - 1));
	const auto secret = QByteArray::fromRawData(
		reinterpret_cast<const char*>(mac.data()),
		mac.size());
	const auto wipe = gsl::finally([&] {
		OPENSSL_cleanse(mac.data(), mac.size());
	});
	auto keystore = CreateAccountKeystore(_basePath);
	if (keystore && _silentOpening) {
		keystore->setSilent();
	}
	auto master = std::make_unique<details::SecretChatMasterKey>(
		_basePath,
		std::move(keystore),
		hasSecretChatDatabase());
	if (!master->loadOrCreate(secret, &_requireKeystore)) {
		_openingCancelled = master->cancelled();
		if (!_openingCancelled) {
			if (master->permanentFailure()) {
				_secretChatDatabaseVersionUnsupported = true;
			}
			if (master->resetAllowed()) {
				_secretChatResetAllowed = true;
			}
		}
		LOG(("SecretChats Error: could not open the master key."));
		return false;
	}
	_logoutAnchor = ReadAnchor(_basePath);
	_secretChatMaster = std::move(master);
	return true;
}

Store::SecretChatsProtection Store::secretChatsProtection() {
	return (!_secretChatsIndexUnreadable && ensureSecretChatMaster())
		? _secretChatMaster->mode()
		: SecretChatsProtection::Locked;
}

void Store::retrySecretChatMaster() {
	_secretChatDatabase.reset();
	_secretChatMaster.reset();
	_secretChatDatabaseVersionUnsupported = false;
	_secretChatResetAllowed = false;
	_secretChatMasterTried = false;
	if (_secretChatsIndexUnreadable) {
		_secretChatsIndexUnreadable = !readSecretChats();
	}
}

bool Store::prepareMediaCache(SecretChatId id) {
	const auto db = secretChatDatabase();
	auto i = _secretChatsMap.find(id);
	if (!db || i == _secretChatsMap.end()) {
		return {};
	}
	using Kind = details::SecretChatDatabase::Collection;
	auto value = QByteArray();
	const auto wipe = gsl::finally([&] { SecretChats::WipeAndClear(value); });
	auto cacheId = FileKey();
	if (!db->transaction([&] {
		auto key = db->get(id.bare, Kind::Account, 3);
		const auto name = db->get(id.bare, Kind::Account, 1);
		if (!key || !name) {
			return false;
		}
		value = std::move(*key);
		if (!value.isEmpty()) {
			cacheId = name->toULongLong();
			return cacheId && value.size() == 64;
		}
		cacheId = GenerateKey(_basePath);
		value.resize(64);
		bytes::set_random(bytes::make_detached_span(value));
		return db->put(id.bare, Kind::Account, 3, value)
			&& db->put(
				id.bare,
				Kind::Account,
				1,
				QByteArray::number(cacheId));
	})) {
		return {};
	}
	const auto path = _basePath
		+ SecretChatMediaCacheFolder()
		+ ToFilePart(cacheId);
	const auto pending = db->list(id.bare, Kind::PendingCacheRemoval, 1);
	if (!pending) {
		return false;
	}
	i->second.mediaCache = cacheId;
	i->second.cachePresent = SecretChatCacheFiles::Recover(path);
	i->second.cacheCleanupPending = !pending->empty();
	if (i->second.cacheCleanupPending
		&& !i->second.cachePresent
		&& !QFileInfo::exists(path)
		&& db->clear(id.bare, Kind::PendingCacheRemoval)) {
		i->second.cacheCleanupPending = false;
	}
	i->second.key = std::move(value);
	return true;
}

bool Store::deferCacheRemovals(
		SecretChatId id,
		const CacheRemovals &removals) {
	Expects(_secretChatChanges.has_value());
	const auto db = _secretChatDatabase.get();
	return db
		&& currentSecretChatExists(id)
		&& ranges::all_of(removals, [&](const auto &entry) {
			return db->put(
				id.bare,
				Collection::PendingCacheRemoval,
				entry.id,
				entry.value);
		});
}

std::optional<Store::CacheRemovals> Store::nextCacheRemovals(
		SecretChatId id,
		const std::vector<int64> &completed) {
	constexpr auto kPageSize = 16;
	const auto db = secretChatDatabase();
	const auto kind = Collection::PendingCacheRemoval;
	if (!db || !currentSecretChatExists(id)) {
		return std::nullopt;
	}
	if (!completed.empty()
		&& !db->transaction([&] {
		return ranges::all_of(completed, [&](int64 msgId) {
			return db->erase(id.bare, kind, msgId);
		});
	})) {
		return std::nullopt;
	}
	return db->list(id.bare, kind, kPageSize);
}

bool Store::removeSecretChat(SecretChatId id, std::optional<bool> revoke) {
	const auto db = secretChatDatabase();
	if (!db || !loadSecretChatDeletions()) {
		return false;
	}
	backupIndex();
	backupDeletions();
	const auto previous = _secretChatDeletions;
	const auto tombstones = _secretChatsTombstones;
	if (!db->transaction(
		[&] {
		if (_secretChatDeletions.uncertain
			&& !publishSecretChatDeletions()) {
			return false;
		}
		for (const auto &op : _secretChatDeletions.operations) {
			if (op.request.chatId == id.bare
				&& op.durable
				&& !ErasePendingDeletion(*db, op)) {
				return false;
			}
		}
		const auto removed
			= std::erase_if(
			_secretChatDeletions.operations,
			[&](
				const auto
					&op) { return op.request.chatId
						== id.bare; });
		return (!removed || publishSecretChatDeletions())
			&& (!revoke
				|| addSecretChatTombstone(
				rawIdFromSecretChatId(id),
				*revoke))
			&& db->removeChat(id.bare);
	})) {
		_secretChatDeletions = previous;
		_secretChatsTombstones = tombstones;
		return false;
	}
	if (_secretChatChanges) {
		std::erase(_secretChatChanges->created, id);
	}
	_secretChatsMap.remove(id);
	_secretChatPendingHidden.remove(id);

	return true;
}

bool Store::addSecretChatTombstone(int32 rawId, bool deleteHistory) {
	backupIndex();
	const auto previous = _secretChatsTombstones;
	_secretChatsTombstones[rawId] = deleteHistory;
	if (writeSecretChatsIndex(currentSecretChatsQts())) {
		return true;
	}
	_secretChatsTombstones = previous;
	return false;
}

void Store::removeSecretChatTombstone(int32 rawId) {
	backupIndex();
	if (const auto previous = _secretChatsTombstones.take(rawId)
		; previous && !writeSecretChatsIndex(currentSecretChatsQts())) {
		_secretChatsTombstones.emplace(rawId, *previous);
	}
}

void Store::setSecretChatsDhVerified(const QByteArray &hash) {
	if (_secretChatsDhVerified != hash) {
		backupIndex();
		const auto previous = std::exchange(_secretChatsDhVerified, hash);
		if (!writeSecretChatsIndex(currentSecretChatsQts())) {
			_secretChatsDhVerified = previous;
		}
	}
}

bool Store::writeDraft(SecretChatId id, bool cursor, QByteArray bytes) {
	const auto wipe = gsl::finally([&] { SecretChats::WipeAndClear(bytes); });
	const auto db = secretChatDatabase();
	if (!db || !hasStoredSecretChat(id) || _secretChatsIndexUnreadable) {
		return false;
	}
	using Kind = details::SecretChatDatabase::Collection;
	const auto ok = bytes.isEmpty()
		? db->erase(id.bare, Kind::Draft, int(cursor))
		: db->put(id.bare, Kind::Draft, int(cursor), bytes);
	if (ok) {
		auto &entry = _secretChatsMap[id];
		auto &value = cursor ? entry.cursor : entry.draft;
		SecretChats::WipeAndClear(value);
		value = std::move(bytes);
	}
	return ok;
}

} // namespace Storage
