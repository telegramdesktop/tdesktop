#pragma once

#include "base/weak_ptr.h"
#include "secret_chats/secret_chats_store.h"

namespace SecretChats {

class ProtocolTransaction final {
public:
	[[nodiscard]] bool active() const;
	[[nodiscard]] bool commit(
		not_null<base::has_weak_ptr*> owner,
		ChatState &state,
		base::flat_map<uint64, int> &sendRetries,
		const Fn<bool()> &operation,
		const Fn<bool()> &persist,
		const Fn<bool(const Fn<bool()>&)> &transaction);
	void afterCommit(Fn<void()> effect);

private:
	std::vector<Fn<void()>> *_effects = nullptr;

};

} // namespace SecretChats
