#pragma once

#include "storage/cache/storage_cache_types.h"

namespace Storage {
namespace Cache {
class Database;
} // namespace Cache

class MediaCache final {
public:
	using Done = FnMut<void(Cache::Error)>;
	using Read = FnMut<void(QByteArray&&)>;

	struct Request {
		enum class Type {
			Get,
			Put,
			PutIfEmpty,
			CopyIfEmpty,
			Remove,
		};

		Type type;
		Cache::Key key;
		Cache::Key to;
		Cache::details::TaggedValue value;
		Done done;
		Read read;

		void run(Cache::Database *database, FnMut<void()> resume = nullptr);
	};

	using Dispatch = Fn<void(Request)>;

	explicit MediaCache(not_null<Cache::Database*> database);
	explicit MediaCache(Dispatch dispatch);

	void get(Cache::Key key, Read done);
	void put(Cache::Key key, QByteArray value, Done done = nullptr);
	void put(
		Cache::Key key,
		Cache::details::TaggedValue value,
		Done done = nullptr);
	void putIfEmpty(Cache::Key key, Cache::details::TaggedValue value);
	void copyIfEmpty(Cache::Key from, Cache::Key to);
	void remove(Cache::Key key, Done done = nullptr);

private:
	Dispatch _dispatch;

};

} // namespace Storage
