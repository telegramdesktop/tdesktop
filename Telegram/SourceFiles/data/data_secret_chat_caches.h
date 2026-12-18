#pragma once

#include "base/flat_map.h"
#include "base/flat_set.h"
#include "base/timer.h"
#include "storage/storage_media_cache.h"
#include "storage/storage_secret_chat_cache_files.h"
#include "storage/storage_secret_chat_queue.h"

#include <deque>

namespace Main {
class Session;
} // namespace Main

namespace Data {

class SecretChatCaches final
	: public std::enable_shared_from_this<SecretChatCaches> {
public:
	explicit SecretChatCaches(not_null<Main::Session*> session);
	~SecretChatCaches();

	[[nodiscard]] Storage::MediaCache *cache(
		SecretChatId id,
		bool create = true);
	void remove(SecretChatId id, const QString &path = {});
	void clear();
	void clear(uint8 tag);
	[[nodiscard]] auto statsOnMain() const
		-> rpl::producer<Storage::Cache::details::Stats>;

private:
	struct Entry;
	using Slot = std::shared_ptr<Entry>;
	using Request = Storage::MediaCache::Request;
	using Files = Storage::SecretChatCacheFiles;
	using Task = SecretChats::Task<>;

	void bind();
	void finish(FnMut<void()> done);
	void submit(const Slot &slot, Request request);
	[[nodiscard]] Task execute(
		const Slot &slot,
		Request &request);
	[[nodiscard]] SecretChats::Task<bool> open(
		const Slot &slot,
		bool create);
	[[nodiscard]] Task close(Slot slot);
	[[nodiscard]] Task maintain();
	[[nodiscard]] Task clearTag(const Slot &slot, uint8 tag);
	void invalidate(const Slot &slot);
	[[nodiscard]] bool available() const;
	void scheduleMaintenance();
	void retryCleanup();
	void scheduleClose();
	void recomputeStats();

	const not_null<Main::Session*> _session;
	base::flat_map<SecretChatId, Slot> _entries;
	std::deque<Slot> _open;
	base::flat_map<QString, Slot> _removing;
	base::flat_set<QString> _removed;
	base::flat_set<QString> _failed;
	base::Timer _retryTimer;
	crl::time _retryDelay = 1000;
	std::deque<Slot> _tagged;
	QString _sweep;
	bool _maintenance = false;
	bool _bound = false;
	bool _closing = false;
	FnMut<void()> _drained;
	rpl::variable<Storage::Cache::details::Stats> _stats;
	base::Timer _closeTimer;
	crl::object_on_queue<Files> _files;
	Storage::SecretChatQueue _queue;

};

} // namespace Data
