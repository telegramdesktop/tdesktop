#pragma once

#include "base/basic_types.h"
#include "base/flat_set.h"
#include "base/timer.h"
#include "data/data_peer_id.h"
#include "storage/file_download.h"

#include <crl/crl_object_on_queue.h>
#include <atomic>
#include <memory>

class mtpFileLoader;

namespace Main {
class Session;
} // namespace Main

namespace SecretChats {
struct FileSecret;
} // namespace SecretChats

namespace Storage {

void CancelSecretDownloads();
void UpdateSecretDownloadExpiration(
	not_null<const Main::Session*> session,
	uint64 fileId,
	TimeId destroyAt);

class SecretFileDownload final
	: public std::enable_shared_from_this<SecretFileDownload> {
public:
	SecretFileDownload(
		not_null<mtpFileLoader*> loader,
		uint64 fileId,
		uint64 remoteId);
	~SecretFileDownload();

	[[nodiscard]] bool start();
	[[nodiscard]] bool hasCapacity() const;
	[[nodiscard]] bool ready();
	void requested(int64 offset);
	[[nodiscard]] bool receive(int64 offset, const QByteArray &data);
	[[nodiscard]] bool read(
		not_null<MediaCache*> cache,
		const Cache::Key &key);
	void cached(QByteArray data);
	void copy(const Core::FileLocation &source);
	void cancel();

	[[nodiscard]] int64 offset() const {
		return _written;
	}
	[[nodiscard]] bool finishing() const {
		return _finishing;
	}

private:
	using Failure = FileLoader::FailureReason;
	class Writer;
	struct Content;
	struct Options;

	[[nodiscard]] bool accessible() const;
	void applyExpiration(TimeId destroyAt);
	void checkExpiration();
	static void discard(std::unique_ptr<Content> content);
	void fail(Failure reason);
	void stored(Failure error, int64 length);
	void prepare();
	void prepareWithKey(SecretChats::FileSecret key);
	void process(std::unique_ptr<Options> options);
	void miss();
	void publish(std::unique_ptr<Content> result);
	void close(bool keep);

	const not_null<mtpFileLoader*> _loader;
	const uint64 _fileId = 0;
	const uint64 _remoteId = 0;
	SecretChatId _chat;
	std::shared_ptr<std::atomic<bool>> _cancelled;
	std::shared_ptr<std::atomic<TimeId>> _destroyAt;
	base::Timer _expiryTimer;
	std::unique_ptr<crl::object_on_queue<Writer>> _writer;
	std::unique_ptr<Content> _cached;
	base::flat_set<int64> _requested;
	size_t _pendingWrites = 0;
	int64 _written = 0;
	bool _bound = false;
	bool _finishing = false;
	bool _closed = false;
	rpl::lifetime _lifetime;

};

} // namespace Storage
