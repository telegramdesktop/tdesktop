#include "data/data_secret_chat_caches.h"

#include "main/main_session.h"
#include "storage/cache/storage_cache_database.h"
#include "storage/file_download.h"
#include "storage/storage_account.h"
#include "storage/storage_encryption.h"

#include <QtCore/QDir>
#include <limits>

namespace Data {
namespace {

constexpr auto kMaxSecretMediaCacheSize = int64(256) * 1024 * 1024;
constexpr auto kMaxOpenSecretChatCaches = 16;
constexpr auto kMaxLiveSecretChatCaches = 24;
constexpr auto kSecretChatCacheIdleTimeout = 10 * crl::time(1000);

} // namespace

SecretChatCaches::SecretChatCaches(not_null<Main::Session*> session)
: _session(session)
, _closeTimer([=] { closeIdle(); }) {
}

SecretChatCaches::~SecretChatCaches() = default;

Storage::Cache::Database *SecretChatCaches::cache(
		SecretChatId id,
		bool create) {
	const auto now = crl::now();
	const auto i = _entries.find(id);
	if (i != _entries.cend() && i->second.open && i->second.database) {
		i->second.lastUsed = now;
		scheduleClose();
		return i->second.database.get();
	}
	auto &local = _session->local();
	if (!create) {
		const auto existingPath = (i != _entries.cend()
			&& !i->second.path.isEmpty())
			? i->second.path
			: local.secretChatMediaCachePath(id);
		if (existingPath.isEmpty() || !QDir(existingPath).exists()) {
			return nullptr;
		}
	}
	auto key = local.secretChatMediaCacheKey(id);
	if (key.empty()) {
		return nullptr;
	}
	const auto path = local.secretChatMediaCachePath(id);
	if (path.isEmpty()) {
		return nullptr;
	}
	evict(id);
	auto &entry = _entries[id];
	entry.path = path;
	entry.generation = ++_nextGeneration;
	entry.lastUsed = now;
	entry.open = true;
	if (!entry.database) {
		auto settings = Storage::Cache::Database::Settings();
		settings.clearOnWrongKey = true;
		settings.maxDataSize = Storage::kMaxFileInMemory;
		settings.totalSizeLimit = kMaxSecretMediaCacheSize;
		entry.database = std::make_shared<Storage::Cache::Database>(
			path,
			settings);
		const auto chatId = id;
		entry.database->statsOnMain(
		) | rpl::on_next([=](Storage::Cache::details::Stats &&stats) {
			updateStats(chatId, std::move(stats));
		}, entry.lifetime);
	}
	const auto database = entry.database;
	const auto generation = entry.generation;
	const auto weakSession = base::make_weak(_session);
	database->open(std::move(key), [=](Storage::Cache::Error error) {
		if (error.type == Storage::Cache::Error::Type::None) {
			return;
		}
		crl::on_main(weakSession, [this, database, id, generation] {
			const auto current = _entries.find(id);
			if (current == _entries.cend()
				|| current->second.generation != generation) {
				return;
			}
			current->second.open = false;
			current->second.database.reset();
			current->second.lifetime.destroy();
			recomputeStats();
			scheduleClose();
		});
	});
	scheduleClose();
	return entry.database.get();
}

void SecretChatCaches::close(SecretChatId id) {
	const auto i = _entries.find(id);
	if (i == _entries.cend() || !i->second.open || !i->second.database) {
		return;
	}
	i->second.open = false;
	i->second.lastUsed = crl::now();
	const auto generation = ++_nextGeneration;
	i->second.generation = generation;
	const auto database = i->second.database;
	const auto weakSession = base::make_weak(_session);
	database->close([this, weakSession, database, id, generation] {
		crl::on_main(weakSession, [this, database, id, generation] {
			const auto current = _entries.find(id);
			if (current == _entries.cend()
				|| current->second.open
				|| current->second.generation != generation) {
				return;
			}
			current->second.database.reset();
			current->second.lifetime.destroy();
		});
	});
}

void SecretChatCaches::evict(SecretChatId keep) {
	while (true) {
		auto openCount = 0;
		auto victim = SecretChatId();
		auto oldest = std::numeric_limits<crl::time>::max();
		for (const auto &[id, entry] : _entries) {
			if (!entry.open || !entry.database) {
				continue;
			}
			++openCount;
			if (id != keep && entry.lastUsed < oldest) {
				oldest = entry.lastUsed;
				victim = id;
			}
		}
		if (openCount < kMaxOpenSecretChatCaches || !victim) {
			break;
		}
		close(victim);
	}
	while (true) {
		auto liveCount = 0;
		auto victim = SecretChatId();
		auto oldest = std::numeric_limits<crl::time>::max();
		for (const auto &[id, entry] : _entries) {
			if (!entry.database) {
				continue;
			}
			++liveCount;
			if (!entry.open && id != keep && entry.lastUsed < oldest) {
				oldest = entry.lastUsed;
				victim = id;
			}
		}
		if (liveCount < kMaxLiveSecretChatCaches || !victim) {
			break;
		}
		auto &entry = _entries[victim];
		const auto database = base::take(entry.database);
		entry.lifetime.destroy();
		database->sync();
	}
}

void SecretChatCaches::closeIdle() {
	const auto now = crl::now();
	auto idle = std::vector<SecretChatId>();
	for (const auto &[id, entry] : _entries) {
		if (entry.open
			&& entry.database
			&& (now - entry.lastUsed >= kSecretChatCacheIdleTimeout)) {
			idle.push_back(id);
		}
	}
	for (const auto id : idle) {
		close(id);
	}
	scheduleClose();
}

void SecretChatCaches::scheduleClose() {
	auto oldest = std::numeric_limits<crl::time>::max();
	for (const auto &[id, entry] : _entries) {
		if (entry.open && entry.database && entry.lastUsed < oldest) {
			oldest = entry.lastUsed;
		}
	}
	if (oldest == std::numeric_limits<crl::time>::max()) {
		_closeTimer.cancel();
		return;
	}
	const auto elapsed = crl::now() - oldest;
	const auto delay = (elapsed >= kSecretChatCacheIdleTimeout)
		? crl::time(1)
		: (kSecretChatCacheIdleTimeout - elapsed);
	if (!_closeTimer.isActive() || _closeTimer.remainingTime() > delay) {
		_closeTimer.callOnce(delay);
	}
}

void SecretChatCaches::updateStats(
		SecretChatId id,
		Storage::Cache::details::Stats &&stats) {
	const auto i = _entries.find(id);
	if (i == _entries.cend()) {
		return;
	}
	i->second.stats = std::move(stats);
	recomputeStats();
}

void SecretChatCaches::recomputeStats() {
	auto total = Storage::Cache::details::Stats();
	for (const auto &[id, entry] : _entries) {
		total.full.count += entry.stats.full.count;
		total.full.totalSize += entry.stats.full.totalSize;
		total.clearing = total.clearing || entry.stats.clearing;
		for (const auto &[tag, summary] : entry.stats.tagged) {
			auto &to = total.tagged[tag];
			to.count += summary.count;
			to.totalSize += summary.totalSize;
		}
	}
	_stats = std::move(total);
}

auto SecretChatCaches::statsOnMain() const
-> rpl::producer<Storage::Cache::details::Stats> {
	return _stats.value();
}

void SecretChatCaches::remove(SecretChatId id, const QString &path) {
	const auto i = _entries.find(id);
	if (i == _entries.cend() || !i->second.database) {
		const auto resolved = !path.isEmpty()
			? path
			: (i != _entries.cend() && !i->second.path.isEmpty())
			? i->second.path
			: _session->local().secretChatMediaCachePath(id);
		if (i != _entries.cend()) {
			_entries.erase(i);
			recomputeStats();
		}
		if (!resolved.isEmpty()) {
			QDir(resolved).removeRecursively();
		}
		return;
	}
	auto entry = base::take(i->second);
	_entries.erase(i);
	recomputeStats();
	scheduleClose();
	const auto database = entry.database;
	const auto cachePath = entry.path;
	const auto generation = entry.generation;
	const auto weakSession = base::make_weak(_session);
	database->close();
	database->waitForCleaner([
		database,
		cachePath,
		weakSession,
		this,
		id,
		generation
	] {
		crl::on_main(
			weakSession,
			[
			this,
			database,
			cachePath,
			id,
			generation
		] {
			const auto current = _entries.find(id);
			if (current != _entries.cend()
				&& current->second.generation != generation) {
				return;
			}
			QDir(cachePath).removeRecursively();
		});
	});
}

void SecretChatCaches::clear() {
	auto &local = _session->local();
	for (const auto id : local.secretChatsIds()) {
		const auto i = _entries.find(id);
		if (i != _entries.cend() && i->second.open && i->second.database) {
			const auto database = i->second.database;
			const auto cachePath = i->second.path;
			const auto generation = i->second.generation;
			const auto weakSession = base::make_weak(_session);
			database->clear([this, weakSession, id, generation, cachePath](
					Storage::Cache::Error error) {
				if (error.type == Storage::Cache::Error::Type::None) {
					return;
				}
				crl::on_main(weakSession, [this, id, generation, cachePath] {
					LOG(("App Error: secret chat media cache clear failed."));
					const auto current = _entries.find(id);
					if (current != _entries.cend()
						&& current->second.generation != generation) {
						return;
					}
					remove(id, cachePath);
				});
			});
			continue;
		}
		if (i != _entries.cend() && i->second.database) {
			remove(id, i->second.path);
			continue;
		}
		if (i != _entries.cend()) {
			i->second.stats = {};
		}
		const auto path = local.secretChatMediaCachePath(id);
		if (!path.isEmpty() && QDir(path).exists()) {
			QDir(path).removeRecursively();
		}
	}
	recomputeStats();
	auto except = std::vector<QString>();
	except.reserve(_entries.size());
	for (const auto &[id, entry] : _entries) {
		if (entry.database) {
			except.push_back(entry.path);
		}
	}
	local.removeSecretChatMediaCacheDirsExcept(except);
}

void SecretChatCaches::clear(uint8 tag) {
	auto clearByTag = [this, tag](
			SecretChatId id,
			Storage::Cache::Database *database) {
		const auto i = _entries.find(id);
		if (i == _entries.cend()) {
			database->clearByTag(tag);
			return;
		}
		const auto cachePath = i->second.path;
		const auto generation = i->second.generation;
		const auto weakSession = base::make_weak(_session);
		database->clearByTag(
			tag,
			[this, weakSession, id, generation, cachePath](
				Storage::Cache::Error error) {
			if (error.type == Storage::Cache::Error::Type::None) {
				return;
			}
			crl::on_main(weakSession, [this, id, generation, cachePath] {
				LOG(("App Error: secret chat media cache clear failed."));
				const auto current = _entries.find(id);
				if (current != _entries.cend()
					&& current->second.generation != generation) {
					return;
				}
				remove(id, cachePath);
			});
		});
	};
	for (const auto id : _session->local().secretChatsIds()) {
		const auto i = _entries.find(id);
		if (i != _entries.cend() && i->second.open && i->second.database) {
			clearByTag(id, i->second.database.get());
			continue;
		}
		const auto path = _session->local().secretChatMediaCachePath(id);
		if (path.isEmpty() || !QDir(path).exists()) {
			continue;
		}
		if (_session->local().secretChatMediaCacheKey(id).empty()) {
			QDir(path).removeRecursively();
		} else if (const auto database = cache(id, false)) {
			clearByTag(id, database);
		}
	}
}

} // namespace Data
