#pragma once

#include "base/timer.h"
#include "base/weak_ptr.h"
#include "secret_chats/secret_chats_task.h"

namespace Main {
class Session;
} // namespace Main

namespace SecretChats {

class ViewRequest final : public base::has_weak_ptr {
public:
	ViewRequest();

	void submit(
		not_null<Main::Session*> session,
		FnMut<Task<>()> action,
		size_t bytes = 0);
	void cancel();

private:
	void schedule();

	base::weak_ptr<Main::Session> _session;
	base::Timer _retry;
	FnMut<Task<>()> _pending;
	size_t _bytes = 0;
	uint64 _revision = 0;
	bool _queued = false;

};

} // namespace SecretChats
