#include "data/data_secret_chat_caches.h"

#include "main/main_session.h"
#include "secret_chats/secret_chats_encryption.h"
#include "storage/cache/storage_cache_database.h"
#include "storage/file_download.h"
#include "storage/storage_account.h"
#include "storage/storage_encryption.h"

#include <QtCore/QFile>
#include <atomic>

namespace Data {
namespace {

using Database = Storage::Cache::Database;
using Queue = Storage::SecretChatQueue;
using Error = Storage::Cache::Error;

constexpr auto kMaxCacheSize = int64(256) * 1024 * 1024;
constexpr auto kMaxOpenCaches = 16;
constexpr auto kIdleTimeout = 10 * crl::time(1000);

} // namespace

struct SecretChatCaches::Entry {
	SecretChatId id;
	QString path;
	QByteArray key;
	std::unique_ptr<Storage::MediaCache> cache;
	std::unique_ptr<Database> database;
	Database::Stats stats;
	rpl::lifetime lifetime;
	std::shared_ptr<std::atomic<uint64>> revision
		= std::make_shared<std::atomic<uint64>>(0);
	base::flat_set<uint8> tags;
	crl::time used = 0;
	bool present = false;
	bool invalid = false;

	~Entry() {
		if (key.isDetached()) {
			SecretChats::WipeAndClear(key);
		}
	}
};

SecretChatCaches::SecretChatCaches(not_null<Main::Session*> session)
: _session(session)
, _retryTimer([=] { retryCleanup(); })
, _closeTimer([=] { scheduleMaintenance(); }) {
}

SecretChatCaches::~SecretChatCaches() = default;

bool SecretChatCaches::available() const {
	return !_closing
		&& _session->local().secretChatsProtection()
		!= Storage::Account::SecretChatsProtection::Locked;
}

void SecretChatCaches::bind() {
	if (std::exchange(_bound, true)) {
		return;
	}
	_session->local().setSecretChatMediaDrain(
		[self = shared_from_this()](FnMut<void()> done) {
			self->finish(std::move(done));
		});
}

void SecretChatCaches::finish(FnMut<void()> done) {
	scheduleMaintenance();
	_closing = true;
	_retryTimer.cancel();
	_closeTimer.cancel();
	_drained = std::move(done);
	for (const auto &[id, slot] : _entries) {
		++*slot->revision;
	}
	_queue.finish([self = shared_from_this()] {
		auto drained = std::move(self->_drained);
		self->_entries.clear();
		drained();
	});
}

Storage::MediaCache *SecretChatCaches::cache(SecretChatId id, bool create) {
	if (!available() || !_sweep.isEmpty()) {
		return nullptr;
	}
	auto &local = _session->local();
	const auto path = local.secretChatMediaCachePath(id);
	if (path.isEmpty()
		|| _removing.contains(path)
		|| _failed.contains(path)) {
		return nullptr;
	}
	if (const auto i = _entries.find(id); i != _entries.end()) {
		const auto &slot = i->second;
		if (slot->path == path) {
			return (create || slot->present) ? slot->cache.get() : nullptr;
		}
		remove(id, slot->path);
	}
	const auto present = local.secretChatMediaCachePresent(id)
		&& !_removed.contains(path);
	if (!create && !present) {
		return nullptr;
	}
	auto key = local.secretChatMediaCacheKey(id);
	if (key.isEmpty()) {
		return nullptr;
	}
	bind();
	auto slot = std::make_shared<Entry>();
	slot->id = id;
	slot->path = path;
	slot->key = std::move(key);
	slot->present = present;
	slot->cache = std::make_unique<Storage::MediaCache>(
		[this, weak = std::weak_ptr<Entry>(slot)](Request request) {
			if (auto strong = weak.lock()) {
				submit(strong, std::move(request));
			} else {
				request.run(nullptr);
			}
		});
	_entries.emplace(id, slot);
	return slot->cache.get();
}

void SecretChatCaches::submit(const Slot &slot, Request request) {
	if (!available() || slot->invalid) {
		request.run(nullptr);
		return;
	}
	using Type = Request::Type;
	const auto remove = (request.type == Type::Remove);
	const auto write = request.type == Type::Put
		|| request.type == Type::PutIfEmpty;
	const auto bytes = size_t(request.value.bytes.size());
	if (remove) {
		++*slot->revision;
	} else if (request.read) {
		const auto revision = slot->revision;
		request.read = [
			revision,
			expected = revision->load(),
			read = std::move(request.read)
		](QByteArray &&value) mutable {
			if (expected != revision->load()) {
				SecretChats::WipeAndClear(value);
			}
			read(std::move(value));
		};
	}
	const auto op = std::make_shared<Request>(std::move(request));
	const auto kind = remove ? Queue::Kind::Control : Queue::Kind::Regular;
	if (!_queue.post([=] { return execute(slot, *op); }, bytes, kind)) {
		if (remove) {
			invalidate(slot);
		}
		op->run(nullptr);
	} else if (write) {
		slot->present = true;
	}
}

auto SecretChatCaches::execute(const Slot &slot, Request &request) -> Task {
	using Type = Request::Type;
	const auto create = request.type == Type::Put
		|| request.type == Type::PutIfEmpty;
	auto ready = !slot->invalid
		&& (!_closing || request.type != Type::Get);
	if (ready) {
		ready = co_await open(slot, create);
	}
	if (!ready) {
		if (!slot->invalid && request.type == Type::Remove) {
			invalidate(slot);
		}
		request.run(nullptr);
		co_return;
	}
	auto failed = std::make_shared<bool>(false);
	if (request.type == Type::Remove) {
		request.done = [failed, done = std::move(request.done)](
				Error error) mutable {
			*failed = (error.type != Error::Type::None);
			if (done) {
				done(std::move(error));
			}
		};
	}
	co_await _queue.wait([&](FnMut<void()> done) {
		request.run(slot->database.get(), std::move(done));
	});
	if (*failed) {
		invalidate(slot);
	}
}

SecretChats::Task<bool> SecretChatCaches::open(
		const Slot &slot,
		bool create) {
	if (slot->database) {
		std::erase(_open, slot);
	} else {
		if (_open.size() == kMaxOpenCaches) {
			co_await close(_open.front());
		}
		if (slot->invalid) {
			co_return false;
		}
		const auto ready = co_await _queue.call(
			_files,
			&Files::prepare,
			slot->path,
			create);
		if (ready == Files::Result::Failed || slot->invalid) {
			co_return false;
		}
		auto settings = Database::Settings();
		settings.clearOnWrongKey = true;
		settings.maxDataSize = Storage::kMaxFileInMemory;
		settings.totalSizeLimit = kMaxCacheSize;
		slot->database = std::make_unique<Database>(slot->path, settings);
		const auto weak = std::weak_ptr<Entry>(slot);
		slot->database->statsOnMain(
		) | rpl::on_next([=](Database::Stats &&stats) {
			if (const auto live = weak.lock(); live && !live->invalid) {
				live->stats = std::move(stats);
				recomputeStats();
			}
		}, slot->lifetime);
		const auto opened = std::make_shared<bool>(false);
		const auto marker = (ready == Files::Result::Marked)
			? slot->path + u"opening"_q
			: QString();
		co_await _queue.wait([&](FnMut<void()> done) {
			auto key = Storage::EncryptionKey(
				bytes::make_vector(bytes::make_span(slot->key)));
			slot->database->open(
				std::move(key),
				[
				opened,
				marker,
				done = std::move(done)
			](Error error) mutable {
				*opened = (error.type == Error::Type::None);
				if (*opened && !marker.isEmpty()) {
					QFile::remove(marker);
				}
				done();
			});
		});
		if (!*opened) {
			slot->lifetime.destroy();
			slot->database.reset();
			co_return false;
		}
		slot->present = true;
		_removed.remove(slot->path);
	}
	slot->used = crl::now();
	_open.push_back(slot);
	scheduleClose();
	co_return !slot->invalid;
}

auto SecretChatCaches::close(Slot slot) -> Task {
	if (!slot->database) {
		co_return;
	}
	std::erase(_open, slot);
	slot->lifetime.destroy();
	slot->database->close();
	co_await _queue.wait([&](FnMut<void()> done) {
		slot->database->waitForCleaner(std::move(done));
	});
	slot->database.reset();
}

void SecretChatCaches::scheduleClose() {
	if (_open.empty() || _closing) {
		_closeTimer.cancel();
		return;
	}
	const auto oldest = _open.front()->used;
	const auto elapsed = crl::now() - oldest;
	const auto delay = std::max(crl::time(1), kIdleTimeout - elapsed);
	if (!_closeTimer.isActive() || _closeTimer.remainingTime() > delay) {
		_closeTimer.callOnce(delay);
	}
}

void SecretChatCaches::invalidate(const Slot &slot) {
	if (std::exchange(slot->invalid, true)) {
		return;
	}
	++*slot->revision;
	if (slot->key.isDetached()) {
		SecretChats::WipeAndClear(slot->key);
	} else {
		slot->key.clear();
	}
	_removing.emplace(slot->path, slot);
	_entries.remove(slot->id);
	scheduleMaintenance();
}

void SecretChatCaches::remove(SecretChatId id, const QString &path) {
	if (!available()) {
		return;
	}
	if (const auto i = _entries.find(id); i != _entries.end()) {
		const auto slot = i->second;
		if (path.isEmpty() || slot->path == path) {
			invalidate(slot);
			recomputeStats();
			return;
		}
	}
	const auto resolved = !path.isEmpty()
		? path
		: _session->local().secretChatMediaCachePath(id);
	if (!resolved.isEmpty() && !_removing.contains(resolved)) {
		bind();
		_removing.emplace(resolved, Slot());
		scheduleMaintenance();
	}
}

void SecretChatCaches::clear() {
	if (!available() || !_sweep.isEmpty()) {
		return;
	}
	bind();
	_sweep = _session->local().basePath();
	for (const auto id : _session->local().secretChatsIds()) {
		const auto path = _session->local().secretChatMediaCachePath(id);
		if (!path.isEmpty()) {
			_removed.emplace(path);
		}
	}
	while (!_entries.empty()) {
		const auto slot = _entries.begin()->second;
		invalidate(slot);
	}
	recomputeStats();
	scheduleMaintenance();
}

void SecretChatCaches::clear(uint8 tag) {
	if (!available() || !_sweep.isEmpty()) {
		return;
	}
	for (const auto id : _session->local().secretChatsIds()) {
		if (!cache(id, false)) {
			continue;
		}
		const auto &slot = _entries[id];
		++*slot->revision;
		if (slot->tags.empty()) {
			_tagged.push_back(slot);
		}
		slot->tags.emplace(tag);
	}
	if (!_tagged.empty()) {
		scheduleMaintenance();
	}
}

void SecretChatCaches::scheduleMaintenance() {
	if (!_maintenance && !_closing) {
		_maintenance = _queue.post(
			[=] { return maintain(); },
			0,
			Queue::Kind::Recovery);
		Assert(_maintenance);
	}
}

auto SecretChatCaches::clearTag(const Slot &slot, uint8 tag) -> Task {
	if (slot->invalid) {
		co_return;
	} else if (!co_await open(slot, false)) {
		invalidate(slot);
		co_return;
	}
	const auto success = std::make_shared<bool>(false);
	co_await _queue.wait([&](FnMut<void()> done) {
		slot->database->clearByTag(
			tag,
			[
			success,
			done = std::move(done)
		](Error error) mutable {
			*success = error.type == Error::Type::None;
			done();
		});
	});
	if (!*success) {
		invalidate(slot);
	} else {
		co_await _queue.wait([&](FnMut<void()> done) {
			slot->database->waitForCleaner(std::move(done));
		});
	}
}

void SecretChatCaches::retryCleanup() {
	if (available()) {
		for (const auto &path : base::take(_failed)) {
			_removing.emplace(path, Slot());
		}
		scheduleMaintenance();
	}
}

auto SecretChatCaches::maintain() -> Task {
	while (true) {
		if (_closing && _queue.size() > 1) {
			co_await _queue.yield();
		}
		if (!_removing.empty()) {
			const auto [path, slot] = *_removing.begin();
			if (slot) {
				co_await close(slot);
			}
			auto removed = true;
			if (_sweep.isEmpty()) {
				removed = co_await _queue.call(_files, &Files::remove, path);
			}
			if (!removed) {
				_failed.emplace(path);
				LOG(("SecretChats Error: removing a media cache failed."));
			} else {
				_removed.emplace(path);
				_failed.remove(path);
			}
			_removing.remove(path);
		} else if (!_sweep.isEmpty()) {
			const auto failures = co_await _queue.call(
				_files,
				&Files::sweep,
				_sweep);
			if (!failures) {
				if (!_closing) {
					break;
				}
			} else {
				_failed = std::move(*failures);
			}
			_sweep.clear();
		} else if (!_tagged.empty()) {
			const auto slot = _tagged.front();
			_tagged.pop_front();
			for (const auto tag : base::take(slot->tags)) {
				co_await clearTag(slot, tag);
			}
		} else if (!_open.empty()
			&& (_closing
				|| crl::now() - _open.front()->used >= kIdleTimeout)) {
			co_await close(_open.front());
		} else {
			break;
		}
	}
	_maintenance = false;
	if (!_closing && (!_failed.empty() || !_sweep.isEmpty())) {
		if (!_retryTimer.isActive()) {
			_retryTimer.callOnce(_retryDelay);
			_retryDelay = std::min(crl::time(30000), 2 * _retryDelay);
		}
	} else {
		_retryDelay = 1000;
		_retryTimer.cancel();
	}
	scheduleClose();
}

void SecretChatCaches::recomputeStats() {
	auto total = Database::Stats();
	for (const auto &[id, slot] : _entries) {
		total.full.count += slot->stats.full.count;
		total.full.totalSize += slot->stats.full.totalSize;
		total.clearing = total.clearing || slot->stats.clearing;
		for (const auto &[tag, summary] : slot->stats.tagged) {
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

} // namespace Data
