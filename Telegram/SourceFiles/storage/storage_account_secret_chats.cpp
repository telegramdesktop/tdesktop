#include "storage/storage_account_secret_chats.h"

#include "secret_chats/secret_chats_encryption.h"
#include "storage/details/storage_file_utilities.h"
#include "storage/storage_account.h"
#include "storage/storage_secret_chat_context.h"

namespace Storage {
namespace {

using SecretChats::Task;
using Store = SecretChatStore;

} // namespace

SecretChatContext &Account::secretContext() {
	if (!_secretContext) {
		_secretContext = std::make_unique<SecretChatContext>(_basePath);
	}
	return *_secretContext;
}

SecretChatQueue &Account::secretChatQueue() {
	return secretContext().queue;
}

SecretChatQueue &Account::secretFileQueue() {
	return secretContext().files;
}

bool Account::retireSecretChats(Fn<void()> done) {
	if (!_secretContext) {
		return false;
	}
	const auto pending = hasSecretChatDatabase()
		|| !_secretChatInitialized
		|| _secretContext->queue.size();
	_secretLogoutScheduled = true;
	_secretContext->reset(true, [=](bool) {
		if (pending) {
			done();
		}
	});
	return pending;
}

void Account::cancelSecretChatJobs() {
	resetSecretChatState(false);
}

void Account::resetSecretChatState(bool logout) {
	if (_secretContext || logout) {
		secretContext().reset(logout);
		_secretContext.reset();
	}
	_secretChatInitialized = false;
	_secretChatProtection = SecretChatsProtection::Locked;
	_secretChatExisting = false;
	_secretChatDeletions = {};
	_secretChatsMap.clear();
	_secretChatsTombstones.clear();
	_secretChatsDhVerified.clear();
	_secretChatsQts = -1;
	_secretChatDatabaseVersionUnsupported = false;
	_secretChatResetAllowed = false;
	_secretChatRecovery = SecretChatRecovery::None;
	_secretChatsIndexUnreadable = false;
	_secretChatTransaction = false;
	_pendingDeadlines.clear();
	_secretChatRollback = false;
	_secretChatRefreshIndex = false;
	_secretChatRefreshDeletions = false;
}

Task<> Account::openSecretChats() {
	if (_secretChatInitialized || !_localKey) {
		co_return;
	}
	if (const auto failed = SecretChatContext::FailedLogout(_basePath)) {
		const auto automatic = failed->automatic
			&& (failed->anchor.size() == 32);
		auto recovered = false;
		if (automatic) {
			recovered = co_await secretContext().retryLogout();
		}
		if (!recovered) {
			const auto hasAnchor = !failed->anchor.isEmpty();
			co_await applySecretChatOpening({
				.existing = true,
				.unreadable = true,
				.incompatible = !automatic && hasAnchor,
				.resetAllowed = hasAnchor,
				.recovery = automatic
					? SecretChatRecovery::Automatic
					: SecretChatRecovery::InterruptedLogout,
			});
			co_return;
		}
	}
	auto profile = SecretChatProfile{
		.path = _basePath,
		.key = _localKey,
		.generation = readPrefGeneric("secret-chats-database"),
	};
	co_await applySecretChatOpening(co_await secretContext().call(
		&Store::open,
		std::move(profile)));
}

void Account::updateSecretChatIndex(SecretChatIndex index) {
	_secretChatsMap = std::move(index.chats);
	_secretChatsTombstones = std::move(index.tombstones);
	_secretChatsDhVerified = std::move(index.dhVerified);
	_secretChatsQts = index.qts;
}

Task<> Account::applySecretChatOpening(SecretChatOpening result) {
	if (result.interruptedLogout) {
		secretContext().blockInterruptedLogout(
			std::move(*result.interruptedLogout));
	}
	_secretChatInitialized = true;
	_secretChatExisting = result.existing;
	_secretChatDatabaseVersionUnsupported = result.incompatible;
	_secretChatResetAllowed = result.resetAllowed;
	_secretChatRecovery = result.recovery;
	_secretChatsIndexUnreadable = result.unreadable;
	_secretChatProtection = result.protection;
	if (result.unreadable) {
		co_return;
	}
	updateSecretChatIndex(std::move(result.index));
	_secretChatDeletions = std::move(result.deletions);
	for (const auto &[id, entry] : _secretChatsMap) {
		_draftsNotReadMap.emplace(peerFromSecretChat(id), true);
	}
	const auto update = [&](
			auto &map,
			DraftPart part) {
		for (auto i = map.begin(); i != map.end();) {
			if (peerIsSecretChat(i->first)) {
				const auto id = peerToSecretChat(i->first);
				const auto chat = _secretChatsMap.find(id);
				if (!i->second
					&& chat != _secretChatsMap.end()
					&& !(part == DraftPart::Text
						? chat->second.draft
						: chat->second.cursor).isEmpty()) {
					(void)queueSecretDraft(id, part, {});
					++i;
					continue;
				}
				i = map.erase(i);
				writeMapDelayed();
			} else {
				++i;
			}
		}
	};
	update(_draftsMap, DraftPart::Text);
	update(_draftCursorsMap, DraftPart::Cursor);
	if (result.generation != readPrefGeneric("secret-chats-database")) {
		auto retired = FileKey();
		if (result.generation) {
			if (!_prefsKey) {
				const auto key = co_await secretContext().call(
					[](Store &, const QString &path) {
						return details::GenerateKey(path);
					},
					_basePath);
				if (!_prefsKey) {
					_prefsKey = key;
					writeMapQueued();
				}
			}
			writePrefGeneric("secret-chats-database", *result.generation);
		} else {
			clearPref("secret-chats-database");
			if (_prefs.empty() && _prefsKey) {
				retired = base::take(_prefsKey);
				writeMapDelayed();
			}
		}
		writePrefs();
		if (retired) {
			co_await secretContext().call(
				[](Store &, const QString &path, FileKey key) {
					details::ClearKey(key, path);
				},
				_basePath,
				retired);
		}
	}
}

Task<bool> Account::ensureSecretChatStorage() {
	if (!_secretChatInitialized) {
		co_await openSecretChats();
	}
	if (!_secretChatInitialized || _secretChatsIndexUnreadable) {
		co_return false;
	}
	if (_secretChatProtection == SecretChatsProtection::Locked) {
		co_await applySecretChatOpening(co_await secretContext().call(
			&Store::unlock,
			SecretChatUnlock::Interactive));
	}
	co_return _secretChatProtection != SecretChatsProtection::Locked;
}

Task<bool> Account::activateSecretChats() {
	co_return co_await ensureSecretChatStorage();
}

bool Account::hasSecretChatDatabase() {
	return _secretChatExisting
		|| readPrefGeneric("secret-chats-database").has_value();
}

Account::SecretChatsProtection Account::secretChatsProtection() {
	return _secretChatsIndexUnreadable
		? SecretChatsProtection::Locked
		: _secretChatProtection;
}

Task<> Account::retrySecretChatMaster(SecretChatUnlock mode) {
	co_await openSecretChats();
	if (const auto failed = SecretChatContext::FailedLogout(_basePath)) {
		if (failed->automatic && failed->anchor.size() == 32) {
			if (co_await secretContext().retryLogout()) {
				_secretChatInitialized = false;
				co_await openSecretChats();
			}
		}
		co_return;
	}
	co_await applySecretChatOpening(co_await secretContext().call(
		&Store::unlock,
		mode));
}

Task<bool> Account::resetIncompatibleSecretChats() {
	if (!canResetSecretChats()
		|| !_secretChatsIndexUnreadable) {
		co_return false;
	}
	if (SecretChatContext::FailedLogout(_basePath)) {
		if (!co_await secretContext().retryLogout()) {
			co_return false;
		}
		_secretChatInitialized = false;
		co_return co_await ensureSecretChatStorage();
	}
	co_await applySecretChatOpening(
		co_await secretContext().call(
			&Store::unlock,
			SecretChatUnlock::Reset));
	co_return !_secretChatsIndexUnreadable;
}

Task<bool> Account::retryableSecretChatReadError() {
	co_return co_await secretContext().call(
		&Store::retryableSecretChatReadError);
}

std::vector<SecretChatId> Account::secretChatsIds() const {
	auto result = std::vector<SecretChatId>();
	result.reserve(_secretChatsMap.size());
	for (const auto &[id, keys] : _secretChatsMap) {
		result.push_back(id);
	}
	return result;
}

bool Account::hasStoredSecretChat(SecretChatId id) const {
	return _secretChatsMap.contains(id);
}

Task<bool> Account::secretChatTransaction(
		Fn<Task<bool>()> operation,
		bool *retryable) {
	if (_secretChatTransaction) {
		if (!_secretChatRollback) {
			if (!co_await operation()) {
				_secretChatRollback = true;
			}
		}
		co_return !_secretChatRollback;
	}
	if (!co_await ensureSecretChatStorage()) {
		if (retryable) {
			*retryable = co_await retryableSecretChatReadError();
		}
		co_return false;
	}
	const auto started = co_await secretContext().call(&Store::begin);
	if (!started.success) {
		if (retryable) {
			*retryable = started.retryable;
		}
		co_return false;
	}
	_secretChatTransaction = true;
	_pendingDeadlines.clear();
	_secretChatRollback = false;
	_secretChatRefreshIndex = false;
	_secretChatRefreshDeletions = false;
	const auto ok = co_await operation();
	const auto result = co_await secretContext().call(
		&Store::finish,
		ok && !_secretChatRollback);
	_secretChatTransaction = false;
	const auto deadlines = base::take(_pendingDeadlines);
	if (result.success) {
		_secretChatsQts = result.qts;
		for (const auto &update : deadlines) {
			_secretChatDeadlines.fire_copy(update);
		}
		if (_secretChatRefreshIndex || !result.created.empty()) {
			updateSecretChatIndex(
				co_await secretContext().call(&Store::index));
		}
	} else if (retryable) {
		*retryable = result.retryable;
	}
	if (_secretChatRefreshDeletions) {
		_secretChatDeletions = co_await secretContext().call(
			&Store::deletions);
	}
	co_return result.success;
}

Task<bool> Account::commitSecretChatInbound(
		std::optional<int32> qts,
		Fn<Task<bool>()> write) {
	co_return co_await secretChatTransaction([&]() -> Task<bool> {
		if (!co_await write()) {
			co_return false;
		} else if (!qts) {
			co_return true;
		}
		co_return co_await writeSecretChatsQts(*qts);
	});
}

Task<bool> Account::writeSecretChatSession(
		SecretChatId id,
		const QByteArray &state,
		const QByteArray &keys) {
	if (!co_await ensureSecretChatStorage()) {
		co_return false;
	}
	if (!co_await secretContext().call(
			&Store::writeSecretChatSession,
			id,
			state,
			keys)) {
		co_return false;
	}
	if (!_secretChatTransaction && !hasStoredSecretChat(id)) {
		_secretChatsMap.emplace(
			id,
			co_await secretContext().call(&Store::chatInfo, id));
	}
	co_return true;
}

Task<bool> Account::writeSecretChatsQts(int32 qts) {
	if (!co_await ensureSecretChatStorage()) {
		co_return false;
	}
	if (!co_await secretContext().call(&Store::writeSecretChatsQts, qts)) {
		co_return false;
	}
	if (!_secretChatTransaction) {
		_secretChatsQts = qts;
	}
	co_return true;
}

Task<bool> Account::enqueueDeferredSecretMessages(
		const std::vector<DeferredSecretMessage> &messages,
		std::optional<int32> qts) {
	if (!co_await ensureSecretChatStorage()) {
		co_return false;
	}
	if (!co_await secretContext().call(
			&Store::enqueueDeferredSecretMessages,
			messages,
			qts)) {
		co_return false;
	}
	if (!_secretChatTransaction && qts) {
		_secretChatsQts = *qts;
	}
	co_return true;
}

Task<bool> Account::addSecretChatTombstone(int32 rawId, bool history) {
	if (!co_await ensureSecretChatStorage()) {
		co_return false;
	}
	if (!co_await secretContext().call(
			&Store::addSecretChatTombstone,
			rawId,
			history)) {
		co_return false;
	}
	if (_secretChatTransaction) {
		_secretChatRefreshIndex = true;
	} else {
		_secretChatsTombstones[rawId] = history;
	}
	co_return true;
}

Task<> Account::removeSecretChatTombstone(int32 rawId) {
	if (co_await ensureSecretChatStorage()) {
		co_await secretContext().call(
			&Store::removeSecretChatTombstone,
			rawId);
		if (_secretChatTransaction) {
			_secretChatRefreshIndex = true;
		} else {
			updateSecretChatIndex(
				co_await secretContext().call(&Store::index));
		}
	}
}

Task<> Account::setSecretChatsDhVerified(const QByteArray &hash) {
	if (co_await ensureSecretChatStorage()) {
		co_await secretContext().call(&Store::setSecretChatsDhVerified, hash);
		if (_secretChatTransaction) {
			_secretChatRefreshIndex = true;
		} else {
			_secretChatsDhVerified = co_await secretContext().call(
				&Store::secretChatsDhVerified);
		}
	}
}

QString Account::secretChatMediaCachePath(SecretChatId id) {
	const auto i = _secretChatsMap.find(id);
	if (i == _secretChatsMap.end() || !i->second.mediaCache) {
		return {};
	}
	return _basePath
		+ u"scmedia_"_q
		+ details::ToFilePart(i->second.mediaCache)
		+ QChar('/');
}

QByteArray Account::secretChatMediaCacheKey(SecretChatId id) const {
	const auto i = _secretChatsMap.find(id);
	if (i == _secretChatsMap.end()
		|| _secretChatsIndexUnreadable
		|| i->second.key.size() != 64) {
		return {};
	}
	return i->second.key;
}

bool Account::secretChatMediaCachePresent(SecretChatId id) const {
	const auto i = _secretChatsMap.find(id);
	return i != _secretChatsMap.end() && i->second.cachePresent;
}

bool Account::secretCacheCleanupPending(SecretChatId id) const {
	const auto i = _secretChatsMap.find(id);
	return i != end(_secretChatsMap) && i->second.cacheCleanupPending;
}

void Account::setSecretChatMediaDrain(FnMut<void(FnMut<void()>)> drain) {
	secretContext().drainMedia = std::move(drain);
}

} // namespace Storage
