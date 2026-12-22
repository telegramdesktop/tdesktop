#pragma once

#include "base/timer.h"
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
	[[nodiscard]] static std::optional<SecretChatInterruptedLogout>
		FailedLogout(const QString &path);
	void blockInterruptedLogout(SecretChatInterruptedLogout state);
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
	rpl::event_stream<> flushDrafts;
	void retryDrafts();
	[[nodiscard]] bool deferDraft(
		SecretChatId id,
		bool cursor,
		size_t size,
		Fn<void()> retry);
	void forgetDraft(SecretChatId id, bool cursor);
	uint64 draftRevision = 0;
	base::flat_map<std::pair<SecretChatId, bool>, uint64> draftVersions;

private:
	friend struct Core::SecretChatsSelftests::Access;

	struct FailedDraft {
		size_t size = 0;
		Fn<void()> retry;
	};
	base::flat_map<std::pair<SecretChatId, bool>, FailedDraft> _failedDrafts;
	base::Timer _draftRetry;
	crl::time _draftDelay = 1000;
	size_t _draftBytes = 0;
	QString _path;
	std::shared_ptr<Worker> _worker;
	std::weak_ptr<SecretChatClosing> _previous;

};

} // namespace Storage
