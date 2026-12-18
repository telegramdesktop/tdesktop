#include "data/data_secret_chat_caches.h"

#include "main/main_session.h"
#include "storage/cache/storage_cache_database.h"
#include "storage/file_download.h"
#include "storage/storage_account.h"
#include "storage/storage_encryption.h"

#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <algorithm>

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
	if (i != _entries.cend()
		&& i->second.database
		&& !i->second.closing) {
		i->second.lastUsed = now;
		std::erase(_open, id);
		_open.push_back(id);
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
	if (path.isEmpty() || _removing.contains(path)) {
		return nullptr;
	}
	auto opening = QString();
	if (QDir(path).exists()) {
		opening = QDir(path).filePath(u"opening"_q);
		auto marker = QFile(opening);
		if (!marker.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
			const auto info = QFileInfo(opening);
			if (!info.isFile()
				|| info.isSymLink()
				|| QFileInfo(QDir(path).absolutePath()).isSymLink()
				|| !QDir(path).removeRecursively()) {
				return nullptr;
			}
			if (!create) {
				return nullptr;
			}
			opening = QString();
		}
	}
	evict(i != _entries.cend() && i->second.database);
	auto &entry = _entries[id];
	entry.path = path;
	entry.generation = ++_nextGeneration;
	entry.lastUsed = now;
	std::erase(_closing, id);
	entry.closing.reset();
	_open.push_back(id);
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
		if (!opening.isEmpty()) {
			QFile::remove(opening);
		}
		if (error.type == Storage::Cache::Error::Type::None) {
			return;
		}
		crl::on_main(weakSession, [this, database, id, generation] {
			const auto current = _entries.find(id);
			if (current == _entries.cend()
				|| current->second.generation != generation) {
				return;
			}
			std::erase(_open, id);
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
	if (i == _entries.cend() || i->second.closing || !i->second.database) {
		return;
	}
	std::erase(_open, id);
	_closing.push_back(id);
	const auto signal = _signal;
	const auto closing = std::make_shared<Closing>();
	i->second.closing = closing;
	const auto generation = ++_nextGeneration;
	i->second.generation = generation;
	const auto database = i->second.database;
	const auto weakSession = base::make_weak(_session);
	database->close([=] {
		{
			const auto lock = std::lock_guard(signal->mutex);
			closing->finished = true;
		}
		signal->changed.notify_one();
		crl::on_main(weakSession, [this, database, id, generation] {
			const auto current = _entries.find(id);
			if (current == _entries.cend()
				|| !current->second.closing
				|| current->second.generation != generation) {
				return;
			}
			std::erase(_closing, id);
			current->second.closing.reset();
			current->second.database.reset();
			current->second.lifetime.destroy();
		});
	});
}

void SecretChatCaches::evict(bool reusing) {
	if (_open.size() >= kMaxOpenSecretChatCaches) {
		close(_open.front());
	}
	if (reusing
		|| _open.size() + _closing.size() < kMaxLiveSecretChatCaches) {
		return;
	}
	auto victim = _closing.end();
	{
		auto lock = std::unique_lock(_signal->mutex);
		_signal->changed.wait(lock, [&] {
			victim = std::find_if(
				_closing.begin(),
				_closing.end(),
				[&](SecretChatId id) {
					return _entries[id].closing->finished;
				});
			return victim != _closing.end();
		});
	}
	auto &entry = _entries[*victim];
	_closing.erase(victim);
	entry.closing.reset();
	entry.lifetime.destroy();
	entry.database.reset();
}

void SecretChatCaches::closeIdle() {
	const auto now = crl::now();
	while (!_open.empty()) {
		const auto id = _open.front();
		if (now - _entries[id].lastUsed < kSecretChatCacheIdleTimeout) {
			break;
		}
		close(id);
	}
	scheduleClose();
}

void SecretChatCaches::scheduleClose() {
	if (_open.empty()) {
		_closeTimer.cancel();
		return;
	}
	const auto oldest = _entries[_open.front()].lastUsed;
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
		if (!resolved.isEmpty() && !_removing.contains(resolved)) {
			QDir(resolved).removeRecursively();
		}
		return;
	}
	std::erase(_open, id);
	std::erase(_closing, id);
	auto entry = base::take(i->second);
	_removing.insert(entry.path);
	_entries.erase(i);
	recomputeStats();
	scheduleClose();
	const auto database = entry.database;
	const auto cachePath = entry.path;
	const auto weakSession = base::make_weak(_session);
	database->close();
	database->waitForCleaner([this, database, cachePath, weakSession] {
		crl::on_main(weakSession, [this, database, cachePath] {
			QDir(cachePath).removeRecursively();
			_removing.erase(cachePath);
		});
	});
}

void SecretChatCaches::clear() {
	auto &local = _session->local();
	for (const auto id : local.secretChatsIds()) {
		const auto i = _entries.find(id);
		if (i != _entries.cend()
			&& i->second.database
			&& !i->second.closing) {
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
		if (!path.isEmpty()
			&& !_removing.contains(path)
			&& QDir(path).exists()) {
			QDir(path).removeRecursively();
		}
	}
	recomputeStats();
	auto except = std::vector<QString>(_removing.begin(), _removing.end());
	except.reserve(except.size() + _open.size() + _closing.size());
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
		if (i != _entries.cend()
			&& i->second.database
			&& !i->second.closing) {
			clearByTag(id, i->second.database.get());
			continue;
		}
		const auto path = _session->local().secretChatMediaCachePath(id);
		if (path.isEmpty()
			|| _removing.contains(path)
			|| !QDir(path).exists()) {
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
