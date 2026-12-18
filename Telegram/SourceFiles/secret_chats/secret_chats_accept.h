#pragma once

#include "secret_chats/secret_chats_store.h"

namespace SecretChats {

struct Acceptance {
	ChatState state;
	bool decline = false;
	bool saved = false;
	bool cancelled = false;

	~Acceptance() {
		WipeState(state);
	}
};

} // namespace SecretChats
