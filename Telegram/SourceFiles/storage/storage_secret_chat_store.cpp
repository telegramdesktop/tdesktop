#include "storage/storage_secret_chat_store.h"

#include "base/openssl_help.h"
#include "mtproto/mtproto_auth_key.h"
#include "secret_chats/secret_chats_encryption.h"
#include "storage/details/storage_file_utilities.h"

#include <QtCore/QDir>

namespace Storage {

using Store = SecretChatStore;
namespace {

using namespace details;
using Collection = details::SecretChatDatabase::Collection;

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

void Store::release() {
	if (_secretChatChanges) {
		const auto aborted = finish(false);
		Assert(!aborted.success);
	}
	_secretChatDatabase.reset();
	_secretChatMaster.reset();
	_secretChatMasterTried = false;
	_secretChatWriterLock.reset();
}

void Store::logout(const QString &path) {
	if (!_basePath.isEmpty() && _basePath != path) {
		return;
	}
	_basePath = path;
	_secretChatDatabase.reset();
	if (!lockSecretChatStore()) {
		LOG(("SecretChats Error: logout could not lock storage."));
		close();
		return;
	}
	const auto elements = ReadSecretChatKeystoreElements(path);
	if (!RemoveSecretChatMasterFiles(path)
		|| !RemoveSecretChatKeystoreElements(path, elements)) {
		LOG(("SecretChats Error: logout could not remove master key."));
	}
	for (const auto &file : QDir(path).entryList(
		{ u"secret-chats.db"_q, u"secret-chats.db-*"_q,
			u"secret-chats.db.anchor"_q, u"secret-chats.db.anchor-*"_q },
			QDir::Files)) {
		if (!QFile::remove(path + file)) {
			LOG(("SecretChats Error: logout could not remove store file."));
		}
	}
	SweepSecretMediaCaches(path, {});
	close();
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
	};
}

SecretChatOpening Store::unlock(bool reset) {
	if (reset) {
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
	_secretChatDatabase.reset();
	_secretChatMaster.reset();
	_secretChatWriterLock.reset();
	_localKey.reset();
	_secretChatChanges.reset();
	_previousIndex.reset();
	_previousDeletions.reset();
	_secretChatMasterTried = false;
	_secretChatDatabaseVersionUnsupported = false;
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
	return _generation.has_value()
		|| QFile::exists(_basePath + u"secret-chats.db"_q)
		|| QFile::exists(_basePath + u"secret-chats.db.anchor"_q);
}

bool Store::lockSecretChatStore() {
	if (!_secretChatWriterLock && QDir().mkpath(_basePath)) {
		_secretChatWriterLock = details::LockSecretChatStore(_basePath);
	}
	return _secretChatWriterLock != nullptr;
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
	auto master = std::make_unique<details::SecretChatMasterKey>(
		_basePath,
		CreateAccountKeystore(_basePath),
		hasSecretChatDatabase());
	if (!master->loadOrCreate(secret)) {
		if (master->permanentFailure()) {
			_secretChatDatabaseVersionUnsupported = true;
		}
		LOG(("SecretChats Error: could not open the master key."));
		return false;
	}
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
	_secretChatMasterTried = false;
	if (_secretChatsIndexUnreadable) {
		_secretChatsIndexUnreadable = !readSecretChats();
	}
}

void Store::removeSecretChatMediaCacheDirsExcept(
		const std::vector<QString> &except) {
	auto good = base::flat_set<QString>();
	good.reserve(except.size());
	for (const auto &path : except) {
		good.emplace(QDir(path).dirName());
	}
	const auto entries = QDir(_basePath).entryInfoList(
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
	i->second.mediaCache = cacheId;
	i->second.key = std::move(value);
	return true;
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
