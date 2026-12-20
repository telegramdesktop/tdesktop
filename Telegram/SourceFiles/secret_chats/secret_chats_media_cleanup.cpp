#include "secret_chats/secret_chats_media_cleanup.h"

#include "data/data_session.h"
#include "data/data_types.h"
#include "main/main_session.h"
#include "secret_chats/secret_chats_chat.h"
#include "secret_chats/secret_chats_instance.h"
#include "storage/storage_account.h"
#include "storage/storage_media_cache.h"
#include "ui/image/image_location.h"

#include <QtCore/QDataStream>

namespace SecretChats {
namespace {

using Key = Storage::Cache::Key;
using Error = Storage::Cache::Error;

} // namespace

std::vector<Key> MediaCacheKeys(
		SecretChatId id,
		const HistoryRecord &record) {
	const auto &file = record.file;
	const auto local = Instance::localFileId(
		id,
		{ record.msgId, record.randomId });
	return std::vector<Key>{
		StorageFileLocation::Encrypted(
			file.dcId,
			file.id,
			file.accessHash,
			local).cacheKey(),
		Data::DocumentCacheKey(file.dcId, file.id),
		Data::DocumentCacheKey(file.dcId, local),
		Data::DocumentThumbCacheKey(file.dcId, file.id),
		Data::DocumentThumbCacheKey(file.dcId, local),
	};
}

auto Chat::cacheRemovals(
		const Storage::details::PendingDeletion &request) const
-> Storage::SecretChatStore::CacheRemovals {
	auto result = Storage::SecretChatStore::CacheRemovals();
	for (const auto &target : request.targets) {
		const auto head = cachedHead(target.msgId);
		if (!head
			|| head->randomId != target.randomId
			|| !head->file.valid()) {
			continue;
		}
		if (result.empty()
			&& !session().data().secretChatCache(id(), false)) {
			break;
		}
		auto &row = result.emplace_back();
		row.id = target.msgId;
		auto stream = QDataStream(&row.value, QIODevice::WriteOnly);
		stream.setVersion(QDataStream::Qt_5_1);
		const auto keys = MediaCacheKeys(id(), *head);
		for (const auto key : keys) {
			stream << quint64(key.high) << quint64(key.low);
		}
	}
	return result;
}

void Chat::scheduleCacheCleanup(std::vector<int64> completed) {
	if (_cacheCleanupScheduled) {
		return;
	}
	_cacheCleanupScheduled = post([
		this,
		completed = std::move(completed)
	]() mutable -> Task<> {
		const auto batch = co_await session().local().nextSecretCacheRemovals(
			id(),
			std::move(completed));
		_cacheCleanupScheduled = false;
		if (!batch) {
			_retryCacheCleanup = true;
			_owner->scheduleChatStorageRetry(id());
			co_return;
		} else if (batch->empty()) {
			co_return;
		}
		const auto cache = session().data().secretChatCache(id(), false);
		if (!cache) {
			co_return;
		}
		auto keys = base::flat_set<Key>();
		auto ids = std::vector<int64>();
		for (const auto &row : *batch) {
			auto stream = QDataStream(row.value);
			stream.setVersion(QDataStream::Qt_5_1);
			while (!stream.atEnd()) {
				auto high = quint64();
				auto low = quint64();
				stream >> high >> low;
				if (stream.status() != QDataStream::Ok) {
					co_return;
				}
				keys.emplace(Key{ high, low });
			}
			ids.push_back(row.id);
		}
		if (keys.empty()) {
			co_return;
		}
		_cacheCleanupScheduled = true;
		const auto weak = base::make_weak(this);
		const auto last = keys.back();
		keys.remove(last);
		for (const auto key : keys) {
			cache->remove(key);
		}
		cache->remove(
			last,
			[weak, ids = std::move(ids)](Error error) mutable {
			const auto ok = (error.type == Error::Type::None);
			crl::on_main([weak, ok, ids = std::move(ids)]() mutable {
				if (weak) {
					weak->_cacheCleanupScheduled = false;
					if (ok) {
						weak->scheduleCacheCleanup(std::move(ids));
					}
				}
			});
		});
	});
	_retryCacheCleanup = !_cacheCleanupScheduled;
}

} // namespace SecretChats
