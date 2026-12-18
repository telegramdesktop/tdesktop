#pragma once

#include "base/weak_ptr.h"
#include "secret_chats/secret_chats_store.h"
#include "secret_chats/secret_chats_task.h"

namespace SecretChats {

class ProtocolTransaction final {
public:
	[[nodiscard]] bool active() const;
	[[nodiscard]] const ChatState &published(const ChatState &state) const {
		return _previous ? *_previous : state;
	}
	[[nodiscard]] Task<bool> commit(
		not_null<base::has_weak_ptr*> owner,
		ChatState &state,
		base::flat_map<uint64, int> &sendRetries,
		const Fn<Task<bool>()> &operation,
		const Fn<Task<bool>()> &persist,
		const Fn<Task<bool>(Fn<Task<bool>()>)> &transaction);
	void afterCommit(Fn<void()> effect);
	void defer(Fn<Task<>()> effect);

private:
	const ChatState *_previous = nullptr;
	std::vector<Fn<Task<>()>> *_effects = nullptr;

};

} // namespace SecretChats
