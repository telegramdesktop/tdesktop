#pragma once

#include "storage/storage_secret_chat_queue.h"
#include "storage/storage_secret_chat_store.h"

namespace Storage {

struct SecretChatClosing;

class SecretChatContext final {
public:
	using Worker = crl::object_on_queue<SecretChatStore>;

	explicit SecretChatContext(const QString &path);
	~SecretChatContext();

	void reset(bool logout, FnMut<void(bool)> erased = nullptr);
	[[nodiscard]] static std::optional<QByteArray> FailedLogout(
		const QString &path);
	void blockInterruptedLogout(QByteArray anchor);
	[[nodiscard]] SecretChats::Task<bool> retryLogout();
	[[nodiscard]] static bool PreventExit(Fn<void()> retry);
	[[nodiscard]] static FnMut<void()> HoldExit();

	template <typename Method, typename ...Args>
	[[nodiscard]] auto call(Method method, Args ...args) {
		return queue.call(*_worker, method, std::move(args)...);
	}

	SecretChatQueue queue;
	SecretChatQueue files;
	FnMut<void(FnMut<void()>)> drainMedia;
	uint64 draftRevision = 0;
	base::flat_map<std::pair<SecretChatId, bool>, uint64> draftVersions;

private:
	friend struct Core::SecretChatsSelftests::Access;

	QString _path;
	std::shared_ptr<Worker> _worker;
	std::weak_ptr<SecretChatClosing> _previous;

};

} // namespace Storage
