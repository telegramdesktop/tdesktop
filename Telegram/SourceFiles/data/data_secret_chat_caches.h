#pragma once

#include "base/flat_map.h"
#include "base/timer.h"
#include "storage/cache/storage_cache_types.h"

#include <condition_variable>
#include <deque>
#include <mutex>
#include <set>

namespace Main {
class Session;
} // namespace Main

namespace Storage::Cache {
class Database;
} // namespace Storage::Cache

namespace Data {

class SecretChatCaches final {
public:
	explicit SecretChatCaches(not_null<Main::Session*> session);
	~SecretChatCaches();

	[[nodiscard]] Storage::Cache::Database *cache(
		SecretChatId id,
		bool create = true);
	void remove(SecretChatId id, const QString &path = {});
	void clear();
	void clear(uint8 tag);
	[[nodiscard]] auto statsOnMain() const
		-> rpl::producer<Storage::Cache::details::Stats>;

private:
	struct CloseSignal {
		std::mutex mutex;
		std::condition_variable changed;
	};

	struct Closing {
		bool finished = false;
	};

	struct Entry {
		QString path;
		std::shared_ptr<Storage::Cache::Database> database;
		Storage::Cache::details::Stats stats;
		rpl::lifetime lifetime;
		uint64 generation = 0;
		crl::time lastUsed = 0;
		std::shared_ptr<Closing> closing;
	};

	void close(SecretChatId id);
	void evict(bool reusing);
	void closeIdle();
	void scheduleClose();
	void updateStats(
		SecretChatId id,
		Storage::Cache::details::Stats &&stats);
	void recomputeStats();

	const not_null<Main::Session*> _session;
	base::flat_map<SecretChatId, Entry> _entries;
	const std::shared_ptr<CloseSignal> _signal
		= std::make_shared<CloseSignal>();
	std::deque<SecretChatId> _open;
	std::deque<SecretChatId> _closing;
	std::set<QString> _removing;
	uint64 _nextGeneration = 0;
	rpl::variable<Storage::Cache::details::Stats> _stats;
	base::Timer _closeTimer;

};

} // namespace Data
