#include "storage/storage_media_cache.h"

#include "storage/cache/storage_cache_database.h"

namespace Storage {
namespace {

template <typename Callback>
[[nodiscard]] Callback Complete(Callback callback, FnMut<void()> resume) {
	if (!resume) {
		return callback;
	}
	return [callback = std::move(callback), resume = std::move(resume)](
			auto &&value) mutable {
		if (callback) {
			callback(std::move(value));
		}
		resume();
	};
}

} // namespace

MediaCache::MediaCache(not_null<Cache::Database*> database)
: MediaCache([=](Request request) { request.run(database); }) {
}

MediaCache::MediaCache(Dispatch dispatch)
: _dispatch(std::move(dispatch)) {
}

void MediaCache::get(Cache::Key key, Read done) {
	_dispatch({
		.type = Request::Type::Get,
		.key = key,
		.read = std::move(done),
	});
}

void MediaCache::put(Cache::Key key, QByteArray value, Done done) {
	put(
		key,
		Cache::details::TaggedValue(std::move(value), 0),
		std::move(done));
}

void MediaCache::put(
		Cache::Key key,
		Cache::details::TaggedValue value,
		Done done) {
	_dispatch({
		.type = Request::Type::Put,
		.key = key,
		.value = std::move(value),
		.done = std::move(done),
	});
}

void MediaCache::putIfEmpty(
		Cache::Key key,
		Cache::details::TaggedValue value) {
	_dispatch({
		.type = Request::Type::PutIfEmpty,
		.key = key,
		.value = std::move(value),
	});
}

void MediaCache::copyIfEmpty(Cache::Key from, Cache::Key to) {
	_dispatch({ .type = Request::Type::CopyIfEmpty, .key = from, .to = to });
}

void MediaCache::remove(Cache::Key key, Done done) {
	_dispatch({
		.type = Request::Type::Remove,
		.key = key,
		.done = std::move(done),
	});
}

void MediaCache::Request::run(
		Cache::Database *database,
		FnMut<void()> resume) {
	if (!database) {
		if (read) {
			read({});
		} else if (done) {
			done({ Cache::Error::Type::IO });
		}
		if (resume) {
			resume();
		}
		return;
	} else if (type == Type::Get) {
		database->get(key, Complete(std::move(read), std::move(resume)));
		return;
	}
	auto finish = Complete(std::move(done), std::move(resume));
	switch (type) {
	case Type::Get: Unexpected("Reading cache in a write operation.");
	case Type::Put:
		database->put(key, std::move(value), std::move(finish));
		break;
	case Type::PutIfEmpty:
		database->putIfEmpty(key, std::move(value), std::move(finish));
		break;
	case Type::CopyIfEmpty:
		database->copyIfEmpty(key, to, std::move(finish));
		break;
	case Type::Remove:
		database->remove(key, std::move(finish));
		break;
	}
}

} // namespace Storage
