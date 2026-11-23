#pragma once

namespace SecretChats {

struct ChatState;

void SetClosedState(
	ChatState &state,
	bool notifyServer,
	bool deleteHistory);

} // namespace SecretChats
